package alpine

import (
	"encoding/binary"
	"hash/crc32"
	"slices"
	"strconv"
)

// putOctal is tar.c put_octal.
func putOctal(s []byte, value uint64, hasZero bool) {
	i := len(s) - 1
	if hasZero {
		s[i] = 0
		i--
	}
	for value != 0 && i >= 0 {
		s[i] = '0' + byte(value%8)
		value /= 8
		i--
	}
	for ; i >= 0; i-- {
		s[i] = '0'
	}
}

// tarHeader is apk_tar_fill_header for a root-owned file.
func tarHeader(typ byte, name string, size int, mode uint32, mtime uint64) []byte {
	h := make([]byte, 512)
	h[156] = typ
	n := copy(h[0:99], name)
	_ = n
	copy(h[265:296], "root")
	copy(h[297:328], "root")
	putOctal(h[124:136], uint64(size), false)
	putOctal(h[108:116], 0, true)
	putOctal(h[116:124], 0, true)
	putOctal(h[100:108], uint64(mode&07777), true)
	putOctal(h[136:148], mtime, false)
	copy(h[257:265], "ustar  \x00")
	for i := 148; i < 156; i++ {
		h[i] = ' '
	}
	sum := 0
	for _, c := range h {
		sum += int(c)
	}
	putOctal(h[148:155], uint64(sum), true)
	return h
}

func tarPad(b []byte, size int) []byte {
	pad := 512 - size&511
	if pad != 512 {
		b = append(b, make([]byte, pad)...)
	}
	return b
}

// tarWriteEntry is apk_tar_write_entry for a regular file.
func tarWriteEntry(b []byte, name string, mode uint32, mtime uint64, data []byte) []byte {
	if len(name) > 99 {
		b = append(b, tarHeader('L', "././@LongLink", len(name), mode, mtime)...)
		b = append(b, name...)
		b = append(b, 0)
		b = tarPad(b, len(name)+1)
	}
	b = append(b, tarHeader('0', name, len(data), mode, mtime)...)
	b = append(b, data...)
	return tarPad(b, len(data))
}

// tarEnd is the two-block end of archive.
func tarEnd(b []byte) []byte { return append(b, make([]byte, 1024)...) }

// dirHashOrder returns dirs (in apk_db_dir_get creation order) in the
// order apk_hash_foreach visits db->installed.dirs (20000 buckets,
// head insertion).
func dirHashOrder(created []string) []string {
	const buckets = 20000
	b := map[uint32][]string{}
	var used []uint32
	for _, d := range created {
		h := murmur3(d, 5381) % buckets
		if b[h] == nil {
			used = append(used, h)
		}
		b[h] = append([]string{d}, b[h]...)
	}
	slices.Sort(used)
	var out []string
	for _, h := range used {
		out = append(out, b[h]...)
	}
	return out
}

// fnmatch is POSIX fnmatch with FNM_PATHNAME and no other flags (musl
// semantics: '*' and '?' do not match '/', brackets with '!' or '^'
// negation and ranges, backslash escapes).
func fnmatch(pat, s string) bool {
	for len(pat) > 0 {
		switch pat[0] {
		case '*':
			for len(pat) > 0 && pat[0] == '*' {
				pat = pat[1:]
			}
			if pat == "" {
				for i := range len(s) {
					if s[i] == '/' {
						return false
					}
				}
				return true
			}
			for i := 0; i <= len(s); i++ {
				if fnmatch(pat, s[i:]) {
					return true
				}
				if i < len(s) && s[i] == '/' {
					return false
				}
			}
			return false
		case '?':
			if s == "" || s[0] == '/' {
				return false
			}
			pat, s = pat[1:], s[1:]
		case '[':
			if s == "" || s[0] == '/' {
				return false
			}
			ok, rest, valid := matchBracket(pat, s[0])
			if !valid {
				if s[0] != '[' {
					return false
				}
				pat, s = pat[1:], s[1:]
				continue
			}
			if !ok {
				return false
			}
			pat, s = rest, s[1:]
		case '\\':
			if len(pat) > 1 {
				pat = pat[1:]
			}
			fallthrough
		default:
			if s == "" || s[0] != pat[0] {
				return false
			}
			pat, s = pat[1:], s[1:]
		}
	}
	return s == ""
}

func matchBracket(pat string, c byte) (match bool, rest string, valid bool) {
	i := 1
	neg := false
	if i < len(pat) && (pat[i] == '!' || pat[i] == '^') {
		neg = true
		i++
	}
	first := true
	for i < len(pat) {
		if pat[i] == ']' && !first {
			return match != neg, pat[i+1:], true
		}
		first = false
		if pat[i] == '/' {
			return false, "", false
		}
		lo := pat[i]
		if lo == '\\' && i+1 < len(pat) {
			i++
			lo = pat[i]
		}
		i++
		hi := lo
		if i+1 < len(pat) && pat[i] == '-' && pat[i+1] != ']' {
			hi = pat[i+1]
			if hi == '\\' && i+2 < len(pat) {
				i++
				hi = pat[i+1]
			}
			i += 2
		}
		if lo <= c && c <= hi {
			match = true
		}
	}
	return false, "", false
}

// aclLine is apk_blob_push_db_acl.
func aclLine(field byte, uid, gid int, mode uint32) string {
	return string(field) + ":" + strconv.Itoa(uid) + ":" + strconv.Itoa(gid) + ":" + strconv.FormatUint(uint64(mode), 8) + "\n"
}

// storedGzip is the deterministic gzip of lib/apk/db/scripts.tar.gz: one
// member, header 1f 8b 08 00, MTIME 0, XFL 0, OS 3, a DEFLATE stream of
// stored blocks of at most 65535 bytes (the last with BFINAL set, an
// empty input giving one empty final block), then CRC32 and ISIZE.
func storedGzip(data []byte) []byte {
	out := []byte{0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 3}
	rest := data
	for {
		n := min(len(rest), 65535)
		final := byte(0)
		if n == len(rest) {
			final = 1
		}
		out = append(out, final, byte(n), byte(n>>8), byte(^n), byte(^n>>8))
		out = append(out, rest[:n]...)
		rest = rest[n:]
		if final == 1 {
			break
		}
	}
	out = binary.LittleEndian.AppendUint32(out, crc32.ChecksumIEEE(data))
	return binary.LittleEndian.AppendUint32(out, uint32(len(data)))
}
