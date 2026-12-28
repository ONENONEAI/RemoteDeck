package main

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"net"
	"strings"
	"sync"
	"sync/atomic"
	"time"
	"unicode/utf8"
)

const (
	wireMagic           = uint32(0x52444B32) // "RDK2"
	wireHeaderSize      = 32
	maxUDPPayloadBytes  = 1300
	maxVideoFragments   = 4096 // Supports crisp 4K IDR keyframes up to ~5.3 MB
	defaultLanAccessKey = "RemoteDeck-LAN-Default-Key-v1"

	channelControlInput = uint8(0)
	channelVideoStream  = uint8(1)
	channelAudioStream  = uint8(2)

	flagKeyFrame  = uint8(1 << 0)
	flagCodecHevc = uint8(1 << 3)

	opPing              = uint8(1)
	opPong              = uint8(2)
	opInputEvent        = uint8(10)
	opDisplayListReq    = uint8(20)
	opDisplayListResp   = uint8(21)
	opSwitchDisplay     = uint8(22)
	opReconfigureStream = uint8(23)
	opForceKeyFrame     = uint8(24)
	opWindowListReq     = uint8(25)
	opWindowListResp    = uint8(26)
	opSwitchWindow      = uint8(27)
	opTriggerCtrlAltDel = uint8(30)
	opSetPrivacyScreen  = uint8(31)
	opPowerAction       = uint8(32)
	opSetHostMute       = uint8(33)
	opClipboardGetReq   = uint8(34)
	opClipboardSet      = uint8(35)
	opClipboardData     = uint8(36)
	opCursorState       = uint8(37)
	opPrivacyState      = uint8(38)

	inputMouseAbs    = uint8(1)
	inputMouseRel    = uint8(2)
	inputMouseBtn    = uint8(3)
	inputMouseWheel  = uint8(4)
	inputKeyHid      = uint8(5)
	inputTextUnicode = uint8(6)
)

type DisplayInfo struct {
	ID        uint32 `json:"id"`
	Label     string `json:"label"`
	X         int32  `json:"x"`
	Y         int32  `json:"y"`
	Width     uint16 `json:"width"`
	Height    uint16 `json:"height"`
	RefreshHz uint16 `json:"refreshHz"`
	IsPrimary bool   `json:"isPrimary"`
	HDR       bool   `json:"hdr"`
}

type WindowInfo struct {
	HWND   string `json:"hwnd"`
	Title  string `json:"title"`
	X      int32  `json:"x"`
	Y      int32  `json:"y"`
	Width  uint16 `json:"width"`
	Height uint16 `json:"height"`
}

type VideoFrame struct {
	Data       []byte
	IsKeyFrame bool
	IsHevc     bool
	Timestamp  uint64
	CodecStr   string
}

// ==================== SipHash-2-4 (Matches wire_types.h byte-for-byte) ====================

func rotl64(x uint64, b uint) uint64 {
	return (x << b) | (x >> (64 - b))
}

func sipRound(v0, v1, v2, v3 uint64) (uint64, uint64, uint64, uint64) {
	v0 += v1
	v1 = rotl64(v1, 13) ^ v0
	v0 = rotl64(v0, 32)
	v2 += v3
	v3 = rotl64(v3, 16) ^ v2
	v0 += v3
	v3 = rotl64(v3, 21) ^ v0
	v2 += v1
	v1 = rotl64(v1, 17) ^ v2
	v2 = rotl64(v2, 32)
	return v0, v1, v2, v3
}

func deriveSipKey128(key string) (uint64, uint64) {
	k0 := uint64(0x736f6d6570736575)
	k1 := uint64(0x646f72616e646f6d)
	for i := 0; i < len(key); i++ {
		b := uint64(key[i])
		if i&1 == 1 {
			k1 = (k1 * 1099511628211) ^ b
		} else {
			k0 = (k0 * 1099511628211) ^ b
		}
	}
	return k0, k1
}

func computePacketAuthTag(hdrZeroTag []byte, payload []byte, accessKey string) uint32 {
	k0, k1 := deriveSipKey128(accessKey)
	v0 := uint64(0x736f6d6570736575) ^ k0
	v1 := uint64(0x646f72616e646f6d) ^ k1
	v2 := uint64(0x6c7967656e657261) ^ k0
	v3 := uint64(0x7465646279746573) ^ k1

	totalLen := len(hdrZeroTag) + len(payload)
	byteAt := func(idx int) byte {
		if idx < len(hdrZeroTag) {
			return hdrZeroTag[idx]
		}
		return payload[idx-len(hdrZeroTag)]
	}

	blocks := totalLen / 8
	for i := 0; i < blocks; i++ {
		base := i * 8
		var m uint64
		for j := 0; j < 8; j++ {
			m |= uint64(byteAt(base+j)) << (8 * uint(j))
		}
		v3 ^= m
		v0, v1, v2, v3 = sipRound(v0, v1, v2, v3)
		v0, v1, v2, v3 = sipRound(v0, v1, v2, v3)
		v0 ^= m
	}

	b := uint64(totalLen&0xFF) << 56
	remStart := blocks * 8
	for idx := 0; idx < totalLen-remStart; idx++ {
		b |= uint64(byteAt(remStart+idx)) << (8 * uint(idx))
	}
	v3 ^= b
	v0, v1, v2, v3 = sipRound(v0, v1, v2, v3)
	v0, v1, v2, v3 = sipRound(v0, v1, v2, v3)
	v0 ^= b

	v2 ^= 0xFF
	for i := 0; i < 4; i++ {
		v0, v1, v2, v3 = sipRound(v0, v1, v2, v3)
	}
	h := v0 ^ v1 ^ v2 ^ v3
	return uint32(h ^ (h >> 32))
}

// ==================== H.264 Annex-B SPS/PPS Extractor ====================

type annexBParser struct {
	mu       sync.Mutex
	sps      []byte
	pps      []byte
	codecStr string
}

func newAnnexBParser() *annexBParser {
	return &annexBParser{codecStr: "avc1.640028"}
}

func splitAnnexBNals(data []byte) [][]byte {
	var nals [][]byte
	n := len(data)
	findStart := func(from int) (int, int) {
		for p := from; p+2 < n; p++ {
			if data[p] == 0 && data[p+1] == 0 {
				if data[p+2] == 1 {
					return p, 3
				}
				if p+3 < n && data[p+2] == 0 && data[p+3] == 1 {
					return p, 4
				}
			}
		}
		return -1, 0
	}

	pos, scLen := findStart(0)
	for pos >= 0 {
		nalStart := pos + scLen
		nextPos, nextSc := findStart(nalStart)
		var nal []byte
		if nextPos >= 0 {
			nal = data[nalStart:nextPos]
		} else {
			nal = data[nalStart:]
		}
		if len(nal) > 0 {
			nals = append(nals, nal)
		}
		if nextPos < 0 {
			break
		}
		pos, scLen = nextPos, nextSc
	}
	return nals
}

func (p *annexBParser) ProcessH264(raw []byte, hintKey bool) ([]byte, bool, string) {
	p.mu.Lock()
	defer p.mu.Unlock()

	nals := splitAnnexBNals(raw)
	hasSPS := false
	hasPPS := false
	hasIDR := hintKey

	for _, nal := range nals {
		nalType := nal[0] & 0x1F
		switch nalType {
		case 7: // SPS
			hasSPS = true
			p.sps = append([]byte{0, 0, 0, 1}, nal...)
			if len(nal) >= 4 {
				p.codecStr = fmt.Sprintf("avc1.%02x%02x%02x", nal[1], nal[2], nal[3])
			}
		case 8: // PPS
			hasPPS = true
			p.pps = append([]byte{0, 0, 0, 1}, nal...)
		case 5: // IDR slice
			hasIDR = true
		}
	}

	if hasIDR && (!hasSPS || !hasPPS) && len(p.sps) > 0 && len(p.pps) > 0 {
		var out bytes.Buffer
		out.Grow(len(p.sps) + len(p.pps) + len(raw))
		if !hasSPS {
			out.Write(p.sps)
		}
		if !hasPPS {
			out.Write(p.pps)
		}
		out.Write(raw)
		return out.Bytes(), true, p.codecStr
	}
	return raw, hasIDR, p.codecStr
}

// ==================== Host UDP Client Bridge ====================

type frameAssembler struct {
	frameID       uint32
	flags         uint8
	tsUs          uint64
	expectedFrags uint16
	receivedFrags uint16
	chunks        [][]byte
}

type HostBridge struct {
	hostAddr  *net.UDPAddr
	accessKey string

	connMu   sync.Mutex
	sendMu   sync.Mutex
	conn     *net.UDPConn
	nextSeq  atomic.Uint32
	running  atomic.Bool
	parser   *annexBParser
	lastRtt  atomic.Uint64
	lastRxMs atomic.Int64

	stateMu       sync.RWMutex
	displays      []DisplayInfo
	activeDisplay uint32
	windows       []WindowInfo
	activeWindow  uint64
	lastClipboard string
	clipRxAccum   bytes.Buffer
	onVideo       func(VideoFrame)
	onAudio       func([]byte)
	onCursor      func(visible uint8, shape uint8, normX uint16, normY uint16)
	onPrivacy     func(enabled bool)
	onDisplays    func([]DisplayInfo, uint32)
	onWindows     func([]WindowInfo, uint64)
	onClipboard   func(string)
	clipWaitCh    chan string
	winWaitCh     chan struct{}
	dispWaitCh    chan struct{}
}

func NewHostBridge(hostIP string, port int, accessKey string) (*HostBridge, error) {
	addr, err := net.ResolveUDPAddr("udp4", fmt.Sprintf("%s:%d", hostIP, port))
	if err != nil {
		return nil, err
	}
	if accessKey == "" {
		accessKey = defaultLanAccessKey
	}
	return &HostBridge{
		hostAddr:   addr,
		accessKey:  accessKey,
		parser:     newAnnexBParser(),
		clipWaitCh: make(chan string, 4),
		winWaitCh:  make(chan struct{}, 4),
		dispWaitCh: make(chan struct{}, 4),
	}, nil
}

func (hb *HostBridge) Start() error {
	conn, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4zero, Port: 0})
	if err != nil {
		return err
	}
	_ = conn.SetReadBuffer(8 * 1024 * 1024)
	_ = conn.SetWriteBuffer(4 * 1024 * 1024)
	hb.connMu.Lock()
	hb.conn = conn
	hb.connMu.Unlock()
	hb.running.Store(true)
	go hb.rxLoop(conn)
	return nil
}

func (hb *HostBridge) Stop() {
	hb.running.Store(false)
	hb.connMu.Lock()
	if hb.conn != nil {
		_ = hb.conn.Close()
		hb.conn = nil
	}
	hb.connMu.Unlock()
}

func (hb *HostBridge) SendControl(payload []byte) error {
	if len(payload) == 0 || len(payload) > maxUDPPayloadBytes {
		return fmt.Errorf("invalid control payload")
	}
	// Serialize seq assignment + WriteToUDP so concurrent goroutines NEVER arrive out-of-order
	// and trigger anti-replay packet drops on RemoteHost!
	hb.sendMu.Lock()
	defer hb.sendMu.Unlock()

	hb.connMu.Lock()
	conn := hb.conn
	hb.connMu.Unlock()
	if conn == nil {
		return fmt.Errorf("bridge not ready")
	}

	seq := hb.nextSeq.Add(1)
	buf := make([]byte, wireHeaderSize+len(payload))
	binary.LittleEndian.PutUint32(buf[0:4], wireMagic)
	buf[4] = channelControlInput
	buf[5] = 0
	binary.LittleEndian.PutUint16(buf[6:8], 0)
	binary.LittleEndian.PutUint16(buf[8:10], 1)
	binary.LittleEndian.PutUint16(buf[10:12], uint16(len(payload)))
	binary.LittleEndian.PutUint32(buf[12:16], 0)
	binary.LittleEndian.PutUint64(buf[16:24], 0)
	binary.LittleEndian.PutUint32(buf[24:28], seq)
	binary.LittleEndian.PutUint32(buf[28:32], 0)
	tag := computePacketAuthTag(buf[:wireHeaderSize], payload, hb.accessKey)
	binary.LittleEndian.PutUint32(buf[28:32], tag)
	copy(buf[wireHeaderSize:], payload)

	_, err := conn.WriteToUDP(buf, hb.hostAddr)
	return err
}

func (hb *HostBridge) SendPing() {
	var p [16]byte
	p[0] = opPing
	binary.LittleEndian.PutUint64(p[8:16], uint64(time.Now().UnixMicro()))
	_ = hb.SendControl(p[:])
}

func (hb *HostBridge) SendInput(kind uint8, pressed bool, x, y int32, code uint32) {
	var p [24]byte
	p[0] = opInputEvent
	p[1] = kind
	if pressed {
		p[2] = 1
	}
	binary.LittleEndian.PutUint32(p[4:8], uint32(x))
	binary.LittleEndian.PutUint32(p[8:12], uint32(y))
	binary.LittleEndian.PutUint32(p[12:16], code)
	binary.LittleEndian.PutUint64(p[16:24], uint64(time.Now().UnixMicro()))
	_ = hb.SendControl(p[:])
}

func (hb *HostBridge) SendForceKeyFrame()  { _ = hb.SendControl([]byte{opForceKeyFrame}) }
func (hb *HostBridge) SendDisplayListReq() { _ = hb.SendControl([]byte{opDisplayListReq}) }
func (hb *HostBridge) SendWindowListReq()  { _ = hb.SendControl([]byte{opWindowListReq}) }
func (hb *HostBridge) SendCtrlAltDel()     { _ = hb.SendControl([]byte{opTriggerCtrlAltDel}) }
func (hb *HostBridge) SendClipGetReq()     { _ = hb.SendControl([]byte{opClipboardGetReq}) }

func (hb *HostBridge) SendSwitchDisplay(id uint32) {
	var p [8]byte
	p[0] = opSwitchDisplay
	binary.LittleEndian.PutUint32(p[4:8], id)
	_ = hb.SendControl(p[:])
}

func (hb *HostBridge) SendSwitchWindow(hwnd uint64) {
	var p [12]byte
	p[0] = opSwitchWindow
	binary.LittleEndian.PutUint64(p[4:12], hwnd)
	_ = hb.SendControl(p[:])
}

func (hb *HostBridge) SendPrivacy(enabled bool, blockInput bool) {
	var p [4]byte
	p[0] = opSetPrivacyScreen
	if enabled {
		p[1] = 1
	}
	if blockInput {
		p[2] = 1
	}
	_ = hb.SendControl(p[:])
}

func (hb *HostBridge) SendHostMute(muted bool) {
	var p [4]byte
	p[0] = opSetHostMute
	if muted {
		p[1] = 1
	}
	_ = hb.SendControl(p[:])
}

func (hb *HostBridge) SendPower(action uint8) {
	var p [4]byte
	p[0] = opPowerAction
	p[1] = action
	binary.LittleEndian.PutUint16(p[2:4], 1)
	_ = hb.SendControl(p[:])
}

func (hb *HostBridge) SendReconfigure(codec uint8, width, height, fps uint16, bitrateKbps uint32) {
	if width < 640 {
		width = 3840
	}
	if height < 360 {
		height = 2160
	}
	var p [16]byte
	p[0] = opReconfigureStream
	p[1] = codec
	binary.LittleEndian.PutUint16(p[4:6], width)
	binary.LittleEndian.PutUint16(p[6:8], height)
	binary.LittleEndian.PutUint16(p[8:10], fps)
	binary.LittleEndian.PutUint32(p[12:16], bitrateKbps)
	_ = hb.SendControl(p[:])
}

// truncateUTF8Safe trims b to at most maxBytes without splitting a multi-byte UTF-8 rune.
func truncateUTF8Safe(b []byte, maxBytes int) []byte {
	if len(b) <= maxBytes {
		return b
	}
	cut := maxBytes
	for cut > 0 && !utf8.RuneStart(b[cut]) {
		cut--
	}
	return b[:cut]
}

func (hb *HostBridge) SendClipboardSet(text string) {
	raw := truncateUTF8Safe([]byte(text), 64000)
	if len(raw) == 0 {
		return
	}
	const chunkMax = 1000
	total := (len(raw) + chunkMax - 1) / chunkMax
	if total > 64 {
		total = 64
	}
	for ci := 0; ci < total; ci++ {
		off := ci * chunkMax
		end := off + chunkMax
		if end > len(raw) {
			end = len(raw)
		}
		chunk := raw[off:end]
		p := make([]byte, 4+len(chunk))
		p[0] = opClipboardSet
		meta := uint8(ci & 0x7F)
		if ci+1 == total {
			meta |= 0x80
		}
		p[1] = meta
		binary.LittleEndian.PutUint16(p[2:4], uint16(len(chunk)))
		copy(p[4:], chunk)
		_ = hb.SendControl(p)
	}
}

func (hb *HostBridge) rxLoop(conn *net.UDPConn) {
	buf := make([]byte, wireHeaderSize+maxUDPPayloadBytes+128)
	inFlight := make(map[uint32]*frameAssembler)
	var newestCompleted uint32
	var lastDelivered uint32
	waitingForIDR := true
	var lastVideoMs int64

	for hb.running.Load() {
		_ = conn.SetReadDeadline(time.Now().Add(200 * time.Millisecond))
		n, _, err := conn.ReadFromUDP(buf)
		if err != nil || n < wireHeaderSize {
			continue
		}

		magic := binary.LittleEndian.Uint32(buf[0:4])
		if magic != wireMagic {
			continue
		}
		payloadSize := int(binary.LittleEndian.Uint16(buf[10:12]))
		if payloadSize > maxUDPPayloadBytes || n < wireHeaderSize+payloadSize {
			continue
		}

		rxTag := binary.LittleEndian.Uint32(buf[28:32])
		var hdrZero [wireHeaderSize]byte
		copy(hdrZero[:], buf[:wireHeaderSize])
		binary.LittleEndian.PutUint32(hdrZero[28:32], 0)
		payload := buf[wireHeaderSize : wireHeaderSize+payloadSize]
		if rxTag != computePacketAuthTag(hdrZero[:], payload, hb.accessKey) {
			continue
		}

		nowMs := time.Now().UnixMilli()
		hb.lastRxMs.Store(nowMs)
		ch := buf[4]

		if ch == channelControlInput {
			hb.handleControlResp(payload)
			continue
		}
		if ch == channelAudioStream {
			if len(payload) >= 8 {
				cp := make([]byte, len(payload))
				copy(cp, payload)
				hb.stateMu.RLock()
				acb := hb.onAudio
				hb.stateMu.RUnlock()
				if acb != nil {
					acb(cp)
				}
			}
			continue
		}
		if ch != channelVideoStream {
			continue
		}

		flags := buf[5]
		fragIdx := binary.LittleEndian.Uint16(buf[6:8])
		fragCount := binary.LittleEndian.Uint16(buf[8:10])
		frameID := binary.LittleEndian.Uint32(buf[12:16])
		tsUs := binary.LittleEndian.Uint64(buf[16:24])

		if fragCount == 0 || fragCount > maxVideoFragments || fragIdx >= fragCount {
			continue
		}
		if frameID == 1 || (lastVideoMs > 0 && nowMs-lastVideoMs > 2000) {
			newestCompleted = 0
			lastDelivered = 0
			waitingForIDR = true
			clear(inFlight)
		}
		lastVideoMs = nowMs

		if newestCompleted > 0 && frameID <= newestCompleted && newestCompleted-frameID < 10000 {
			continue
		}

		fa, ok := inFlight[frameID]
		if !ok {
			if len(inFlight) >= 8 {
				var oldest uint32 = ^uint32(0)
				for k := range inFlight {
					if k < oldest {
						oldest = k
					}
				}
				delete(inFlight, oldest)
				// Incomplete frame evicted -> reference chain broken, request immediate IDR!
				waitingForIDR = true
				hb.SendForceKeyFrame()
			}
			fa = &frameAssembler{
				frameID:       frameID,
				flags:         flags,
				tsUs:          tsUs,
				expectedFrags: fragCount,
				chunks:        make([][]byte, fragCount),
			}
			inFlight[frameID] = fa
		}
		if fa.expectedFrags != fragCount {
			continue
		}
		if fa.chunks[fragIdx] == nil {
			cp := make([]byte, len(payload))
			copy(cp, payload)
			fa.chunks[fragIdx] = cp
			fa.receivedFrags++
		}

		if fa.receivedFrags == fa.expectedFrags {
			total := 0
			for _, c := range fa.chunks {
				total += len(c)
			}
			assembled := make([]byte, 0, total)
			for _, c := range fa.chunks {
				assembled = append(assembled, c...)
			}
			delete(inFlight, frameID)
			newestCompleted = frameID

			isHevc := (fa.flags & flagCodecHevc) != 0
			isKey := (fa.flags & flagKeyFrame) != 0
			codecStr := "hvc1.1.6.L120.90"
			if !isHevc {
				assembled, isKey, codecStr = hb.parser.ProcessH264(assembled, isKey)
			}

			// Zero-artifact P-frame chain guard: never forward orphan P-frames if a reference frame was lost
			if isKey {
				waitingForIDR = false
				lastDelivered = frameID
			} else {
				if waitingForIDR || (lastDelivered > 0 && frameID != lastDelivered+1) {
					waitingForIDR = true
					hb.SendForceKeyFrame()
					continue
				}
				lastDelivered = frameID
			}

			hb.stateMu.RLock()
			cb := hb.onVideo
			hb.stateMu.RUnlock()
			if cb != nil {
				cb(VideoFrame{
					Data:       assembled,
					IsKeyFrame: isKey,
					IsHevc:     isHevc,
					Timestamp:  fa.tsUs,
					CodecStr:   codecStr,
				})
			}
		}
	}
}

func (hb *HostBridge) handleControlResp(payload []byte) {
	if len(payload) == 0 {
		return
	}
	switch payload[0] {
	case opPong:
		if len(payload) >= 16 {
			sentUs := binary.LittleEndian.Uint64(payload[8:16])
			nowUs := uint64(time.Now().UnixMicro())
			if nowUs >= sentUs && nowUs-sentUs < 10_000_000 {
				hb.lastRtt.Store(nowUs - sentUs)
			}
		}
	case opCursorState:
		if len(payload) < 8 {
			return
		}
		vis := payload[1]
		shape := payload[2]
		nx := binary.LittleEndian.Uint16(payload[4:6])
		ny := binary.LittleEndian.Uint16(payload[6:8])
		hb.stateMu.RLock()
		ccb := hb.onCursor
		hb.stateMu.RUnlock()
		if ccb != nil {
			ccb(vis, shape, nx, ny)
		}
	case opPrivacyState:
		if len(payload) < 2 {
			return
		}
		enabled := payload[1] != 0
		hb.stateMu.RLock()
		pcb := hb.onPrivacy
		hb.stateMu.RUnlock()
		if pcb != nil {
			pcb(enabled)
		}
	case opDisplayListResp:
		if len(payload) < 4 {
			return
		}
		count := int(payload[1])
		activeID := uint32(binary.LittleEndian.Uint16(payload[2:4]))
		var list []DisplayInfo
		off := 4
		for i := 0; i < count && off+20 <= len(payload); i++ {
			d := DisplayInfo{
				ID:        binary.LittleEndian.Uint32(payload[off : off+4]),
				X:         int32(binary.LittleEndian.Uint32(payload[off+4 : off+8])),
				Y:         int32(binary.LittleEndian.Uint32(payload[off+8 : off+12])),
				Width:     binary.LittleEndian.Uint16(payload[off+12 : off+14]),
				Height:    binary.LittleEndian.Uint16(payload[off+14 : off+16]),
				RefreshHz: binary.LittleEndian.Uint16(payload[off+16 : off+18]),
				IsPrimary: payload[off+18] != 0,
				HDR:       payload[off+19] != 0,
			}
			d.Label = fmt.Sprintf("屏幕 %d (%dx%d)", d.ID, d.Width, d.Height)
			list = append(list, d)
			off += 20
		}
		hb.stateMu.Lock()
		hb.displays = list
		hb.activeDisplay = activeID
		cb := hb.onDisplays
		hb.stateMu.Unlock()
		select {
		case hb.dispWaitCh <- struct{}{}:
		default:
		}
		if cb != nil {
			cb(list, activeID)
		}
	case opWindowListResp:
		if len(payload) < 12 {
			return
		}
		count := int(payload[1])
		activeHwnd := binary.LittleEndian.Uint64(payload[4:12])
		var list []WindowInfo
		off := 12
		for i := 0; i < count && off+84 <= len(payload); i++ {
			hwnd := binary.LittleEndian.Uint64(payload[off : off+8])
			titleRaw := payload[off+20 : off+84]
			if nul := bytes.IndexByte(titleRaw, 0); nul >= 0 {
				titleRaw = titleRaw[:nul]
			}
			list = append(list, WindowInfo{
				HWND:   fmt.Sprintf("%d", hwnd),
				X:      int32(binary.LittleEndian.Uint32(payload[off+8 : off+12])),
				Y:      int32(binary.LittleEndian.Uint32(payload[off+12 : off+16])),
				Width:  binary.LittleEndian.Uint16(payload[off+16 : off+18]),
				Height: binary.LittleEndian.Uint16(payload[off+18 : off+20]),
				Title:  strings.TrimSpace(string(titleRaw)),
			})
			off += 84
		}
		hb.stateMu.Lock()
		hb.windows = list
		hb.activeWindow = activeHwnd
		cb := hb.onWindows
		hb.stateMu.Unlock()
		select {
		case hb.winWaitCh <- struct{}{}:
		default:
		}
		if cb != nil {
			cb(list, activeHwnd)
		}
	case opClipboardData:
		if len(payload) < 4 {
			return
		}
		chunkMeta := payload[1]
		idx := chunkMeta & 0x7F
		isFinal := (chunkMeta & 0x80) != 0
		tLen := int(binary.LittleEndian.Uint16(payload[2:4]))
		if tLen > len(payload)-4 {
			tLen = len(payload) - 4
		}
		hb.stateMu.Lock()
		if idx == 0 {
			hb.clipRxAccum.Reset()
		}
		if tLen > 0 && hb.clipRxAccum.Len()+tLen <= 65536 {
			hb.clipRxAccum.Write(payload[4 : 4+tLen])
		}
		if !isFinal {
			hb.stateMu.Unlock()
			return
		}
		text := hb.clipRxAccum.String()
		hb.clipRxAccum.Reset()
		hb.lastClipboard = text
		cb := hb.onClipboard
		hb.stateMu.Unlock()
		select {
		case hb.clipWaitCh <- text:
		default:
		}
		if cb != nil {
			cb(text)
		}
	}
}

func (hb *HostBridge) SnapshotDisplays() ([]DisplayInfo, uint32) {
	hb.stateMu.RLock()
	defer hb.stateMu.RUnlock()
	out := make([]DisplayInfo, len(hb.displays))
	copy(out, hb.displays)
	return out, hb.activeDisplay
}

func (hb *HostBridge) SnapshotWindows() ([]WindowInfo, uint64) {
	hb.stateMu.RLock()
	defer hb.stateMu.RUnlock()
	out := make([]WindowInfo, len(hb.windows))
	copy(out, hb.windows)
	return out, hb.activeWindow
}
