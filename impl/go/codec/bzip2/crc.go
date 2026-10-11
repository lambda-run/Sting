package bzip2

// bzip2's CRC is CRC-32/BZIP2: polynomial 0x04C11DB7, most significant bit
// first, initial value and final xor 0xFFFFFFFF (applied by the caller).
// Slicing by 8 over 8 tables.
var crcTab = func() (t [8][256]uint32) {
	for i := range 256 {
		c := uint32(i) << 24
		for range 8 {
			if c&0x80000000 != 0 {
				c = c<<1 ^ 0x04C11DB7
			} else {
				c <<= 1
			}
		}
		t[0][i] = c
	}
	for i := range 256 {
		for k := 1; k < 8; k++ {
			t[k][i] = t[k-1][i]<<8 ^ t[0][t[k-1][i]>>24]
		}
	}
	return t
}()

func crcUpdate(crc uint32, p []byte) uint32 {
	for len(p) >= 8 {
		c := crc ^ (uint32(p[0])<<24 | uint32(p[1])<<16 | uint32(p[2])<<8 | uint32(p[3]))
		crc = crcTab[7][c>>24] ^ crcTab[6][c>>16&0xFF] ^ crcTab[5][c>>8&0xFF] ^ crcTab[4][c&0xFF] ^
			crcTab[3][p[4]] ^ crcTab[2][p[5]] ^ crcTab[1][p[6]] ^ crcTab[0][p[7]]
		p = p[8:]
	}
	for _, b := range p {
		crc = crc<<8 ^ crcTab[0][byte(crc>>24)^b]
	}
	return crc
}
