package fsat

// Kept platform-independent so shared version-policy vectors run on Linux too.
func beneathDarwinRelease(release string) bool {
	var parts [3]uint32
	part, digits := 0, 0
	for i := 0; i <= len(release); i++ {
		if i == len(release) || release[i] == '.' {
			if digits == 0 || part == 2 && i != len(release) || part != 2 && i == len(release) {
				return false
			}
			if i != len(release) {
				part++
				digits = 0
			}
			continue
		}
		c := release[i]
		if c < '0' || c > '9' || parts[part] > (2147483647-uint32(c-'0'))/10 {
			return false
		}
		parts[part] = parts[part]*10 + uint32(c-'0')
		digits++
	}
	return parts[0] > 24 || parts[0] == 24 && parts[1] >= 5
}
