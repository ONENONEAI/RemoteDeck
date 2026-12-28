package main

import (
	"crypto/aes"
	"crypto/cipher"
	"crypto/rand"
	"crypto/sha256"
	"encoding/base64"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"log"
	"net/url"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"github.com/gorilla/websocket"
)

// Alma-Relay inspired Zero-Knowledge Outbound 443 E2EE Architecture:
//  1. Host initiates outbound WSS port 443 only (zero NIC/router/firewall modifications).
//  2. Routing uses one-way SHA-256 roomHash; 256-bit AES-GCM master key lives ONLY on host disk
//     and inside the QR URL "#key=..." fragment (never transmitted to the relay server!).
//  3. Every frame is encrypted end-to-end with AES-256-GCM:
//       [0xEE][12B directional nonce][AES-256-GCM([innerType:1B (`0x01`=Text, `0x02`=Binary)] || payload)]
//  4. Video streaming stays dormant (0 KB/s) on the relay until a peer passes GCM authentication!

const (
	e2eeMagicByte      = byte(0xEE)
	e2eeDirHostToPeer  = byte(0x01)
	e2eeDirPeerToHost  = byte(0x02)
	e2eeInnerTextJSON  = byte(0x01)
	e2eeInnerBinaryRaw = byte(0x02)
)

type E2EEConfig struct {
	RoomSecret string
	RoomHash   string
	KeyRaw     []byte // 32 bytes (256-bit AES-GCM)
	KeyB64URL  string
}

func loadOrInitE2EEConfig(certDir string) (*E2EEConfig, error) {
	_ = os.MkdirAll(certDir, 0o700)
	roomSecret := loadOrCreateSecretFile(filepath.Join(certDir, "e2ee_room.txt"), func() string {
		return randomSecretHex(16)
	})
	sum := sha256.Sum256([]byte("alma-e2ee-room-v1|" + roomSecret))
	roomHash := hex.EncodeToString(sum[:])[:32]

	keyPath := filepath.Join(certDir, "e2ee_master.key")
	var keyRaw []byte
	if raw, err := os.ReadFile(keyPath); err == nil {
		if dec, err2 := base64.RawURLEncoding.DecodeString(strings.TrimSpace(string(raw))); err2 == nil && len(dec) == 32 {
			keyRaw = dec
		}
	}
	if len(keyRaw) != 32 {
		keyRaw = make([]byte, 32)
		if _, err := rand.Read(keyRaw); err != nil {
			return nil, err
		}
		_ = os.WriteFile(keyPath, []byte(base64.RawURLEncoding.EncodeToString(keyRaw)), 0o600)
	}

	return &E2EEConfig{
		RoomSecret: roomSecret,
		RoomHash:   roomHash,
		KeyRaw:     keyRaw,
		KeyB64URL:  base64.RawURLEncoding.EncodeToString(keyRaw),
	}, nil
}

type e2eeCipher struct {
	aead       cipher.AEAD
	txDir      byte
	rxDir      byte
	salt       [3]byte
	txSeq      atomic.Uint64
	rxHighest  uint64
	rxMu       sync.Mutex
}

func newE2EECipher(key32 []byte, txDir, rxDir byte) (*e2eeCipher, error) {
	if len(key32) != 32 {
		return nil, errors.New("AES-256-GCM requires 32-byte key")
	}
	block, err := aes.NewCipher(key32)
	if err != nil {
		return nil, err
	}
	aead, err := cipher.NewGCM(block)
	if err != nil {
		return nil, err
	}
	ec := &e2eeCipher{
		aead:  aead,
		txDir: txDir,
		rxDir: rxDir,
	}
	_, _ = rand.Read(ec.salt[:])
	return ec, nil
}

func (ec *e2eeCipher) SealFrame(innerType byte, payload []byte) []byte {
	seq := ec.txSeq.Add(1)
	var nonce [12]byte
	nonce[0] = ec.txDir
	copy(nonce[1:4], ec.salt[:])
	binary.BigEndian.PutUint64(nonce[4:12], seq)

	plain := make([]byte, 1+len(payload))
	plain[0] = innerType
	copy(plain[1:], payload)

	ct := ec.aead.Seal(nil, nonce[:], plain, nil)
	out := make([]byte, 1+12+len(ct))
	out[0] = e2eeMagicByte
	copy(out[1:13], nonce[:])
	copy(out[13:], ct)
	return out
}

func (ec *e2eeCipher) OpenFrame(wire []byte) (byte, []byte, error) {
	if len(wire) < 1+12+16+1 || wire[0] != e2eeMagicByte {
		return 0, nil, errors.New("invalid E2EE envelope")
	}
	nonce := wire[1:13]
	if nonce[0] != ec.rxDir {
		return 0, nil, errors.New("direction reflection blocked")
	}
	seq := binary.BigEndian.Uint64(nonce[4:12])

	plain, err := ec.aead.Open(nil, nonce, wire[13:], nil)
	if err != nil || len(plain) < 1 {
		return 0, nil, errors.New("E2EE GCM authentication failed")
	}

	ec.rxMu.Lock()
	// Allow fresh browser session (seq == 1) while blocking replay within active stream
	if seq == 1 {
		ec.rxHighest = 1
	} else if ec.rxHighest > 64 && seq+64 < ec.rxHighest {
		ec.rxMu.Unlock()
		return 0, nil, errors.New("replayed E2EE packet blocked")
	} else if seq > ec.rxHighest {
		ec.rxHighest = seq
	}
	ec.rxMu.Unlock()

	return plain[0], plain[1:], nil
}

func normalizeRelayBaseURL(raw string) (httpBase string, wsEndpoint string, err error) {
	s := strings.TrimSpace(raw)
	if s == "" {
		return "", "", nil
	}
	if !strings.Contains(s, "://") {
		s = "https://" + s
	}
	u, err := url.Parse(s)
	if err != nil || u.Host == "" {
		return "", "", fmt.Errorf("无效的中继地址")
	}
	httpScheme := "https"
	wsScheme := "wss"
	if strings.EqualFold(u.Scheme, "http") || strings.EqualFold(u.Scheme, "ws") {
		httpScheme = "http"
		wsScheme = "ws"
	}
	httpBase = fmt.Sprintf("%s://%s", httpScheme, u.Host)
	wsPath := strings.TrimRight(u.Path, "/")
	if !strings.HasSuffix(wsPath, "/ws/e2ee") {
		wsPath += "/ws/e2ee"
	}
	wsEndpoint = fmt.Sprintf("%s://%s%s", wsScheme, u.Host, wsPath)
	return httpBase, wsEndpoint, nil
}

// E2EERelaySupervisor manages the hot-reloadable outbound 443 WSS zero-knowledge tunnel.
type E2EERelaySupervisor struct {
	gw        *Gateway
	cfg       *E2EEConfig
	certDir   string
	mu        sync.RWMutex
	baseURL   string
	connected bool
	lastErr   string
	cancelCh  chan struct{}
}

func NewE2EERelaySupervisor(gw *Gateway, cfg *E2EEConfig, certDir, initialURL string) *E2EERelaySupervisor {
	saved := strings.TrimSpace(initialURL)
	if saved == "" {
		if b, err := os.ReadFile(filepath.Join(certDir, "relay_url.txt")); err == nil {
			saved = strings.TrimSpace(string(b))
		}
	}
	sup := &E2EERelaySupervisor{
		gw:      gw,
		cfg:     cfg,
		certDir: certDir,
	}
	if saved != "" {
		_ = sup.SetRelayURL(saved)
	}
	return sup
}

func (s *E2EERelaySupervisor) SetRelayURL(raw string) error {
	httpBase, wsEndpoint, err := normalizeRelayBaseURL(raw)
	if err != nil {
		return err
	}
	_ = os.WriteFile(filepath.Join(s.certDir, "relay_url.txt"), []byte(httpBase), 0o600)

	s.mu.Lock()
	if s.cancelCh != nil {
		close(s.cancelCh)
		s.cancelCh = nil
	}
	s.baseURL = httpBase
	s.connected = false
	s.lastErr = ""
	if httpBase == "" {
		s.mu.Unlock()
		return nil
	}
	stopCh := make(chan struct{})
	s.cancelCh = stopCh
	s.mu.Unlock()

	go s.runTunnelLoop(wsEndpoint, stopCh)
	return nil
}

func (s *E2EERelaySupervisor) ShareLink() (baseURL string, fullE2EEURL string, connected bool, lastErr string) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	if s.baseURL == "" {
		return "", "", false, ""
	}
	// Fragment "#key=..." stays strictly client-side in browser & QR scan (zero-knowledge relay!)
	link := fmt.Sprintf("%s/?room=%s#key=%s", s.baseURL, s.cfg.RoomHash, s.cfg.KeyB64URL)
	return s.baseURL, link, s.connected, s.lastErr
}

func (s *E2EERelaySupervisor) runTunnelLoop(wsEndpoint string, stopCh chan struct{}) {
	dialURL := fmt.Sprintf("%s?room=%s&role=host", wsEndpoint, url.QueryEscape(s.cfg.RoomHash))

	for {
		select {
		case <-stopCh:
			return
		default:
		}

		conn, _, err := websocket.DefaultDialer.Dial(dialURL, nil)
		if err != nil {
			s.mu.Lock()
			s.connected = false
			s.lastErr = err.Error()
			s.mu.Unlock()
			select {
			case <-stopCh:
				return
			case <-time.After(4 * time.Second):
				continue
			}
		}

		ec, err := newE2EECipher(s.cfg.KeyRaw, e2eeDirHostToPeer, e2eeDirPeerToHost)
		if err != nil {
			_ = conn.Close()
			return
		}

		s.mu.Lock()
		s.connected = true
		s.lastErr = ""
		s.mu.Unlock()
		log.Printf("[Alma-E2EE] Outbound 443 zero-knowledge tunnel active -> %s (room=%s...)", wsEndpoint, s.cfg.RoomHash[:8])

		s.serveEncryptedConn(conn, ec, stopCh)

		s.mu.Lock()
		s.connected = false
		s.mu.Unlock()

		select {
		case <-stopCh:
			return
		case <-time.After(2 * time.Second):
		}
	}
}

func (s *E2EERelaySupervisor) serveEncryptedConn(conn *websocket.Conn, ec *e2eeCipher, stopCh chan struct{}) {
	conn.SetReadLimit(512 * 1024)
	c := &wsClient{
		conn:     conn,
		videoCh:  make(chan []byte, 3),
		audioCh:  make(chan []byte, 8),
		cursorCh: make(chan []byte, 1),
		textCh:   make(chan []byte, 32),
		done:     make(chan struct{}),
	}
	c.awaitingIDR.Store(true)
	c.audioOn.Store(true)
	// Dormant until an authenticated E2EE peer sends a valid GCM-signed packet!
	var peerActive atomic.Bool

	go func() {
		select {
		case <-stopCh:
			c.Close()
		case <-c.done:
		}
	}()

	defer func() {
		s.gw.unregisterClient(c)
		c.Close()
	}()

	// Encrypted writer goroutine + 25s ping keepalive for Cloudflare Durable Object hibernation friendliness
	go func() {
		pingTicker := time.NewTicker(25 * time.Second)
		defer pingTicker.Stop()
		for {
			select {
			case <-c.done:
				return
			case <-pingTicker.C:
				_ = conn.SetWriteDeadline(time.Now().Add(5 * time.Second))
				if conn.WriteMessage(websocket.PingMessage, nil) != nil {
					c.Close()
					return
				}
			case msg := <-c.textCh:
				if !peerActive.Load() {
					continue
				}
				enc := ec.SealFrame(e2eeInnerTextJSON, msg)
				_ = conn.SetWriteDeadline(time.Now().Add(5 * time.Second))
				if conn.WriteMessage(websocket.BinaryMessage, enc) != nil {
					c.Close()
					return
				}
			case cur := <-c.cursorCh:
				if !peerActive.Load() {
					continue
				}
				enc := ec.SealFrame(e2eeInnerBinaryRaw, cur)
				_ = conn.SetWriteDeadline(time.Now().Add(5 * time.Second))
				if conn.WriteMessage(websocket.BinaryMessage, enc) != nil {
					c.Close()
					return
				}
			case aud := <-c.audioCh:
				if !peerActive.Load() {
					continue
				}
				enc := ec.SealFrame(e2eeInnerBinaryRaw, aud)
				_ = conn.SetWriteDeadline(time.Now().Add(5 * time.Second))
				if conn.WriteMessage(websocket.BinaryMessage, enc) != nil {
					c.Close()
					return
				}
			case frame := <-c.videoCh:
				if !peerActive.Load() {
					continue
				}
				enc := ec.SealFrame(e2eeInnerBinaryRaw, frame)
				_ = conn.SetWriteDeadline(time.Now().Add(5 * time.Second))
				if conn.WriteMessage(websocket.BinaryMessage, enc) != nil {
					c.Close()
					return
				}
			}
		}
	}()

	for {
		mt, data, err := conn.ReadMessage()
		if err != nil {
			return
		}
		// Relay control signals (e.g. {"relay":"peer_left"} so host immediately sleeps video upload!)
		if mt == websocket.TextMessage {
			var rmsg struct {
				Relay string `json:"relay"`
			}
			if json.Unmarshal(data, &rmsg) == nil && rmsg.Relay == "peer_left" {
				peerActive.Store(false)
				s.gw.unregisterClient(c)
			}
			continue
		}
		if mt != websocket.BinaryMessage {
			continue
		}

		innerType, plain, err := ec.OpenFrame(data)
		if err != nil {
			continue
		}

		// First valid AES-256-GCM authenticated packet wakes the host stream!
		if !peerActive.Swap(true) {
			c.awaitingIDR.Store(true)
			s.gw.registerAndPrimeClient(c)
		}

		if innerType == e2eeInnerBinaryRaw {
			s.gw.handleBinaryInput(plain)
		} else if innerType == e2eeInnerTextJSON {
			s.gw.handleJSONCommand(c, plain)
		}
	}
}
