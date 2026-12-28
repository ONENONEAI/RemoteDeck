package main

import (
	"fmt"
	"strings"
)

// Pure-Go ISO/IEC 18004 QR Code SVG generator (Versions 4..8, ECC Level L).
// Supports pairing & E2EE URLs up to 192 bytes with zero external dependencies.

type qrSpec struct {
	version     int
	size        int
	numBlocks   int
	dataPerBlk  int
	ecPerBlk    int
	alignCoords []int
}

var qrSpecs = []qrSpec{
	{version: 4, size: 33, numBlocks: 1, dataPerBlk: 80, ecPerBlk: 20, alignCoords: []int{6, 26}},
	{version: 5, size: 37, numBlocks: 1, dataPerBlk: 108, ecPerBlk: 26, alignCoords: []int{6, 30}},
	{version: 6, size: 41, numBlocks: 2, dataPerBlk: 68, ecPerBlk: 18, alignCoords: []int{6, 34}},
	{version: 7, size: 45, numBlocks: 2, dataPerBlk: 78, ecPerBlk: 20, alignCoords: []int{6, 22, 38}},
	{version: 8, size: 49, numBlocks: 2, dataPerBlk: 97, ecPerBlk: 24, alignCoords: []int{6, 24, 42}},
}

func (s qrSpec) totalDataBytes() int {
	return s.numBlocks * s.dataPerBlk
}

func gfMul(a, b byte) byte {
	var p byte
	for i := 0; i < 8; i++ {
		if (b & 1) != 0 {
			p ^= a
		}
		hi := (a & 0x80) != 0
		a <<= 1
		if hi {
			a ^= 0x1D // x^8 + x^4 + x^3 + x^2 + 1 (0x11D)
		}
		b >>= 1
	}
	return p
}

func rsGeneratorPoly(ecLen int) []byte {
	poly := []byte{1}
	var root byte = 1
	for i := 0; i < ecLen; i++ {
		next := make([]byte, len(poly)+1)
		for j, c := range poly {
			next[j] ^= c
			next[j+1] ^= gfMul(c, root)
		}
		poly = next
		root = gfMul(root, 2)
	}
	return poly
}

func rsEncode(data []byte, ecLen int) []byte {
	gen := rsGeneratorPoly(ecLen)
	rem := make([]byte, ecLen)
	for _, b := range data {
		factor := b ^ rem[0]
		copy(rem, rem[1:])
		rem[ecLen-1] = 0
		for i := 0; i < ecLen; i++ {
			rem[i] ^= gfMul(gen[i+1], factor)
		}
	}
	return rem
}

func encodeQRData(raw []byte, dataCap int) []byte {
	bits := make([]uint8, 0, dataCap*8)
	pushBits := func(val int, n int) {
		for i := n - 1; i >= 0; i-- {
			bits = append(bits, uint8((val>>i)&1))
		}
	}
	// Byte mode indicator = 0100, 8-bit character count (Versions 1..9)
	pushBits(0b0100, 4)
	pushBits(len(raw), 8)
	for _, b := range raw {
		pushBits(int(b), 8)
	}
	for i := 0; i < 4 && len(bits) < dataCap*8; i++ {
		bits = append(bits, 0)
	}
	for len(bits)%8 != 0 {
		bits = append(bits, 0)
	}
	out := make([]byte, 0, dataCap)
	for i := 0; i < len(bits); i += 8 {
		var v byte
		for j := 0; j < 8; j++ {
			v = (v << 1) | bits[i+j]
		}
		out = append(out, v)
	}
	padBytes := [2]byte{0xEC, 0x11}
	for idx := 0; len(out) < dataCap; idx++ {
		out = append(out, padBytes[idx&1])
	}
	return out
}

func qrFormatBits(eccBits int, mask int) uint16 {
	data := ((eccBits & 0x3) << 3) | (mask & 0x7)
	rem := data << 10
	for i := 14; i >= 10; i-- {
		if (rem & (1 << i)) != 0 {
			rem ^= 0x537 << (i - 10)
		}
	}
	return uint16(((data << 10) | rem) ^ 0x5412)
}

func qrVersionBits(version int) uint32 {
	rem := uint32(version) << 12
	for i := 17; i >= 12; i-- {
		if (rem & (1 << uint(i))) != 0 {
			rem ^= 0x1F25 << uint(i-12)
		}
	}
	return (uint32(version) << 12) | rem
}

func buildInterleavedCodewords(raw []byte, spec qrSpec) []byte {
	dataCW := encodeQRData(raw, spec.totalDataBytes())
	if spec.numBlocks == 1 {
		ecCW := rsEncode(dataCW, spec.ecPerBlk)
		return append(dataCW, ecCW...)
	}
	dataBlocks := make([][]byte, spec.numBlocks)
	ecBlocks := make([][]byte, spec.numBlocks)
	for b := 0; b < spec.numBlocks; b++ {
		blk := dataCW[b*spec.dataPerBlk : (b+1)*spec.dataPerBlk]
		dataBlocks[b] = blk
		ecBlocks[b] = rsEncode(blk, spec.ecPerBlk)
	}
	allCW := make([]byte, 0, spec.numBlocks*(spec.dataPerBlk+spec.ecPerBlk))
	for i := 0; i < spec.dataPerBlk; i++ {
		for b := 0; b < spec.numBlocks; b++ {
			allCW = append(allCW, dataBlocks[b][i])
		}
	}
	for i := 0; i < spec.ecPerBlk; i++ {
		for b := 0; b < spec.numBlocks; b++ {
			allCW = append(allCW, ecBlocks[b][i])
		}
	}
	return allCW
}

func RenderQRSVG(content string) string {
	raw := []byte(content)
	spec := qrSpecs[len(qrSpecs)-1]
	for _, candidate := range qrSpecs {
		if len(raw) <= candidate.totalDataBytes()-2 {
			spec = candidate
			break
		}
	}
	if len(raw) > spec.totalDataBytes()-2 {
		raw = raw[:spec.totalDataBytes()-2]
	}

	allCW := buildInterleavedCodewords(raw, spec)

	n := spec.size
	grid := make([][]bool, n)
	reserved := make([][]bool, n)
	for r := 0; r < n; r++ {
		grid[r] = make([]bool, n)
		reserved[r] = make([]bool, n)
	}

	setMod := func(r, c int, dark bool) {
		if r >= 0 && r < n && c >= 0 && c < n {
			grid[r][c] = dark
			reserved[r][c] = true
		}
	}

	placeFinder := func(tr, tc int) {
		for dr := -1; dr <= 7; dr++ {
			for dc := -1; dc <= 7; dc++ {
				r, c := tr+dr, tc+dc
				if r < 0 || r >= n || c < 0 || c >= n {
					continue
				}
				inOuter := dr >= 0 && dr <= 6 && dc >= 0 && dc <= 6 && (dr == 0 || dr == 6 || dc == 0 || dc == 6)
				inInner := dr >= 2 && dr <= 4 && dc >= 2 && dc <= 4
				setMod(r, c, inOuter || inInner)
			}
		}
	}
	placeFinder(0, 0)
	placeFinder(0, n-7)
	placeFinder(n-7, 0)

	// Alignment patterns (skip the 3 finder corners)
	lastIdx := len(spec.alignCoords) - 1
	for ir, ar := range spec.alignCoords {
		for ic, ac := range spec.alignCoords {
			if (ir == 0 && ic == 0) || (ir == 0 && ic == lastIdx) || (ir == lastIdx && ic == 0) {
				continue
			}
			for dr := -2; dr <= 2; dr++ {
				for dc := -2; dc <= 2; dc++ {
					dark := dr == -2 || dr == 2 || dc == -2 || dc == 2 || (dr == 0 && dc == 0)
					setMod(ar+dr, ac+dc, dark)
				}
			}
		}
	}

	// Timing patterns
	for i := 8; i < n-8; i++ {
		if !reserved[6][i] {
			setMod(6, i, i%2 == 0)
		}
		if !reserved[i][6] {
			setMod(i, 6, i%2 == 0)
		}
	}

	// Version Information blocks (Versions >= 7)
	if spec.version >= 7 {
		vBits := qrVersionBits(spec.version)
		for i := 0; i < 18; i++ {
			bit := ((vBits >> uint(i)) & 1) != 0
			r := i / 3
			c := n - 11 + (i % 3)
			setMod(r, c, bit) // top-right
			setMod(c, r, bit) // bottom-left
		}
	}

	// Dark module & reserve format info strips
	setMod(n-8, 8, true)
	for i := 0; i <= 8; i++ {
		if !reserved[8][i] {
			reserved[8][i] = true
		}
		if !reserved[i][8] {
			reserved[i][8] = true
		}
	}
	for i := 0; i < 8; i++ {
		reserved[8][n-1-i] = true
		reserved[n-1-i][8] = true
	}

	// Place codeword bits in upward/downward 2-column zigzag + Mask 0 ((r+c)%2 == 0)
	bitIdx := 0
	totalBits := len(allCW) * 8
	up := true
	for col := n - 1; col > 0; col -= 2 {
		if col == 6 {
			col--
		}
		for step := 0; step < n; step++ {
			r := step
			if up {
				r = n - 1 - step
			}
			for dc := 0; dc < 2; dc++ {
				c := col - dc
				if reserved[r][c] {
					continue
				}
				var bit bool
				if bitIdx < totalBits {
					b := allCW[bitIdx>>3]
					bit = ((b >> (7 - uint(bitIdx&7))) & 1) != 0
					bitIdx++
				}
				if (r+c)%2 == 0 {
					bit = !bit
				}
				grid[r][c] = bit
			}
		}
		up = !up
	}

	// Write Format Info (ECC Level L = 01, Mask = 000)
	fmtBits := qrFormatBits(0b01, 0)
	fBit := func(i int) bool { return ((fmtBits >> uint(i)) & 1) != 0 }

	tlCoords := [15][2]int{
		{8, 0}, {8, 1}, {8, 2}, {8, 3}, {8, 4}, {8, 5}, {8, 7}, {8, 8},
		{7, 8}, {5, 8}, {4, 8}, {3, 8}, {2, 8}, {1, 8}, {0, 8},
	}
	for i := 0; i < 15; i++ {
		grid[tlCoords[i][0]][tlCoords[i][1]] = fBit(14 - i)
	}
	for i := 0; i < 7; i++ {
		grid[n-1-i][8] = fBit(14 - i)
	}
	for i := 7; i < 15; i++ {
		grid[8][n-15+i] = fBit(14 - i)
	}

	quiet := 3
	dim := n + quiet*2
	var sb strings.Builder
	sb.Grow(dim * dim * 8)
	fmt.Fprintf(&sb, `<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 %d %d" shape-rendering="crispEdges">`, dim, dim)
	fmt.Fprintf(&sb, `<rect width="%d" height="%d" fill="#FFFFFF"/>`, dim, dim)
	sb.WriteString(`<path fill="#09090B" d="`)
	for r := 0; r < n; r++ {
		for c := 0; c < n; c++ {
			if grid[r][c] {
				fmt.Fprintf(&sb, "M%d,%dh1v1h-1z", c+quiet, r+quiet)
			}
		}
	}
	sb.WriteString(`"/></svg>`)
	return sb.String()
}
