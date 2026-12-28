package main

import (
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha1"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"log"
	"math/big"
	"net"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"time"

	"github.com/gorilla/websocket"
)

const (
	maxHTTPBodyBytes = 64 * 1024 // 64 KB cap against OOM body attacks
	maxWSMessageSize = 64 * 1024 // 64 KB cap on WebSocket frames
	pbkdfIterations  = 60000     // Iterated HMAC-SHA256 stretching against GPU cracking
)

// ==================== Protocol Models ====================

type Envelope struct {
	Type       string          `json:"type"`
	Seq        uint64          `json:"seq,omitempty"`
	SessionID  string          `json:"session_id,omitempty"`
	FromDevice string          `json:"from_device,omitempty"`
	ToDevice   string          `json:"to_device,omitempty"`
	Timestamp  int64           `json:"ts"`
	Payload    json.RawMessage `json:"payload,omitempty"`
}

type OnlinePayload struct {
	Role      string         `json:"role"`
	LanIPs    []string       `json:"lan_ips,omitempty"`
	LanSubnet string         `json:"lan_subnet,omitempty"`
	MacAddr   string         `json:"mac_addr,omitempty"`
	Features  map[string]int `json:"features,omitempty"`
}

type UserRecord struct {
	UserID       string `json:"user_id"`
	Account      string `json:"account"`
	PasswordSalt string `json:"password_salt"`
	PasswordHash string `json:"password_hash"`
	CreatedAt    int64  `json:"created_at"`
}

type DeviceRecord struct {
	DeviceID      string         `json:"device_id"`
	DeviceSecret  string         `json:"device_secret"`
	OwnerUserID   string         `json:"owner_user_id,omitempty"`
	Alias         string         `json:"alias"`
	OSVersion     string         `json:"os_version"`
	Ed25519PubKey string         `json:"ed25519_pubkey,omitempty"`
	MacAddr       string         `json:"mac_addr,omitempty"`
	LanIPs        []string       `json:"lan_ips,omitempty"`
	LanSubnet     string         `json:"lan_subnet,omitempty"`
	Features      map[string]int `json:"features,omitempty"`
	LastSeenAt    int64          `json:"last_seen_at"`
}

type StoreData struct {
	Users   map[string]*UserRecord   `json:"users"`
	Devices map[string]*DeviceRecord `json:"devices"`
}

// ==================== Persistence Store ====================

type Store struct {
	mu   sync.RWMutex
	path string
	data StoreData
}

func NewStore(path string) *Store {
	s := &Store{
		path: path,
		data: StoreData{
			Users:   make(map[string]*UserRecord),
			Devices: make(map[string]*DeviceRecord),
		},
	}
	if path != "" {
		if raw, err := os.ReadFile(path); err == nil {
			_ = json.Unmarshal(raw, &s.data)
			if s.data.Users == nil {
				s.data.Users = make(map[string]*UserRecord)
			}
			if s.data.Devices == nil {
				s.data.Devices = make(map[string]*DeviceRecord)
			}
		}
	}
	return s
}

func (s *Store) saveLocked() error {
	if s.path == "" {
		return nil
	}
	if err := os.MkdirAll(filepath.Dir(s.path), 0o755); err != nil {
		return err
	}
	raw, err := json.MarshalIndent(s.data, "", "  ")
	if err != nil {
		return err
	}
	tmp := s.path + ".tmp"
	if err := os.WriteFile(tmp, raw, 0o600); err != nil {
		return err
	}
	return os.Rename(tmp, s.path)
}

// ==================== Rate Limiter ====================

type ipBucket struct {
	tokens     float64
	lastRefill time.Time
}

type RateLimiter struct {
	mu      sync.Mutex
	buckets map[string]*ipBucket
	rate    float64 // tokens per second
	burst   float64
}

func NewRateLimiter(perMinute int, burst int) *RateLimiter {
	return &RateLimiter{
		buckets: make(map[string]*ipBucket),
		rate:    float64(perMinute) / 60.0,
		burst:   float64(burst),
	}
}

func (rl *RateLimiter) Allow(r *http.Request) bool {
	host, _, err := net.SplitHostPort(r.RemoteAddr)
	if err != nil {
		host = r.RemoteAddr
	}
	now := time.Now()
	rl.mu.Lock()
	defer rl.mu.Unlock()

	if len(rl.buckets) > 4096 {
		for k, b := range rl.buckets {
			if now.Sub(b.lastRefill) > 10*time.Minute {
				delete(rl.buckets, k)
			}
		}
	}

	b, ok := rl.buckets[host]
	if !ok {
		rl.buckets[host] = &ipBucket{tokens: rl.burst - 1, lastRefill: now}
		return true
	}
	elapsed := now.Sub(b.lastRefill).Seconds()
	b.tokens = minFloat(rl.burst, b.tokens+elapsed*rl.rate)
	b.lastRefill = now
	if b.tokens < 1.0 {
		return false
	}
	b.tokens -= 1.0
	return true
}

func minFloat(a, b float64) float64 {
	if a < b {
		return a
	}
	return b
}

// ==================== Crypto & Token Helpers ====================

func randomHex(nBytes int) string {
	b := make([]byte, nBytes)
	_, _ = rand.Read(b)
	return hex.EncodeToString(b)
}

func randomNineDigitID() string {
	n, err := rand.Int(rand.Reader, big.NewInt(900000000))
	if err != nil {
		return fmt.Sprintf("%09d", time.Now().UnixNano()%900000000+100000000)
	}
	return fmt.Sprintf("%09d", n.Int64()+100000000)
}

// PBKDF2-HMAC-SHA256 equivalent key stretching (60,000 rounds, stdlib-only).
func hashPassword(salt, password string) string {
	key := []byte(password)
	block := []byte(salt)
	u := make([]byte, sha256.Size)
	out := make([]byte, sha256.Size)

	mac := hmac.New(sha256.New, key)
	mac.Write(block)
	mac.Write([]byte{0, 0, 0, 1})
	copy(u, mac.Sum(nil))
	copy(out, u)

	for i := 1; i < pbkdfIterations; i++ {
		mac.Reset()
		mac.Write(u)
		sum := mac.Sum(nil)
		copy(u, sum)
		for j := 0; j < sha256.Size; j++ {
			out[j] ^= u[j]
		}
	}
	return hex.EncodeToString(out)
}

type jwtClaims struct {
	Sub string `json:"sub"`
	Exp int64  `json:"exp"`
}

func mintJWT(userID, secret string, ttl time.Duration) (string, error) {
	header := base64.RawURLEncoding.EncodeToString([]byte(`{"alg":"HS256","typ":"JWT"}`))
	claimsBytes, err := json.Marshal(jwtClaims{
		Sub: userID,
		Exp: time.Now().Add(ttl).Unix(),
	})
	if err != nil {
		return "", err
	}
	payload := base64.RawURLEncoding.EncodeToString(claimsBytes)
	signingInput := header + "." + payload
	mac := hmac.New(sha256.New, []byte(secret))
	mac.Write([]byte(signingInput))
	sig := base64.RawURLEncoding.EncodeToString(mac.Sum(nil))
	return signingInput + "." + sig, nil
}

func verifyJWT(token, secret string) (string, error) {
	parts := strings.Split(token, ".")
	if len(parts) != 3 {
		return "", errors.New("invalid token format")
	}
	signingInput := parts[0] + "." + parts[1]
	mac := hmac.New(sha256.New, []byte(secret))
	mac.Write([]byte(signingInput))
	expectedSig := base64.RawURLEncoding.EncodeToString(mac.Sum(nil))
	if subtle.ConstantTimeCompare([]byte(parts[2]), []byte(expectedSig)) != 1 {
		return "", errors.New("invalid signature")
	}
	claimsBytes, err := base64.RawURLEncoding.DecodeString(parts[1])
	if err != nil {
		return "", err
	}
	var c jwtClaims
	if err := json.Unmarshal(claimsBytes, &c); err != nil {
		return "", err
	}
	if time.Now().Unix() > c.Exp {
		return "", errors.New("token expired")
	}
	return c.Sub, nil
}

// GenerateTurnCredentials follows coturn's use-auth-secret (RFC 8489 REST API) spec.
func GenerateTurnCredentials(subject, sharedSecret string, ttlSec int64, nowUnix int64) (string, string) {
	expireAt := nowUnix + ttlSec
	username := fmt.Sprintf("%d:%s", expireAt, subject)
	mac := hmac.New(sha1.New, []byte(sharedSecret))
	mac.Write([]byte(username))
	credential := base64.StdEncoding.EncodeToString(mac.Sum(nil))
	return username, credential
}

// ==================== WebSocket Connection Hub ====================

type ClientConn struct {
	deviceID string
	userID   string
	ws       *websocket.Conn
	writeMu  sync.Mutex
}

func (c *ClientConn) WriteRaw(msg []byte) error {
	c.writeMu.Lock()
	defer c.writeMu.Unlock()
	_ = c.ws.SetWriteDeadline(time.Now().Add(5 * time.Second))
	return c.ws.WriteMessage(websocket.TextMessage, msg)
}

func (c *ClientConn) WriteJSON(v any) error {
	raw, err := json.Marshal(v)
	if err != nil {
		return err
	}
	return c.WriteRaw(raw)
}

type Hub struct {
	mu      sync.RWMutex
	clients map[string]*ClientConn
}

func NewHub() *Hub {
	return &Hub{clients: make(map[string]*ClientConn)}
}

func (h *Hub) Register(c *ClientConn) {
	h.mu.Lock()
	old := h.clients[c.deviceID]
	h.clients[c.deviceID] = c
	h.mu.Unlock()
	if old != nil && old != c {
		_ = old.ws.Close()
	}
}

func (h *Hub) Unregister(c *ClientConn) {
	h.mu.Lock()
	if cur, ok := h.clients[c.deviceID]; ok && cur == c {
		delete(h.clients, c.deviceID)
	}
	h.mu.Unlock()
}

func (h *Hub) Get(deviceID string) (*ClientConn, bool) {
	h.mu.RLock()
	c, ok := h.clients[deviceID]
	h.mu.RUnlock()
	return c, ok
}

func (h *Hub) OnlineCount() int {
	h.mu.RLock()
	n := len(h.clients)
	h.mu.RUnlock()
	return n
}

// ==================== Server Core ====================

type relayPeer struct {
	ws   *websocket.Conn
	wmu  sync.Mutex
}

func (p *relayPeer) WriteMessage(mt int, data []byte) error {
	p.wmu.Lock()
	defer p.wmu.Unlock()
	_ = p.ws.SetWriteDeadline(time.Now().Add(4 * time.Second))
	return p.ws.WriteMessage(mt, data)
}

type relayRoom struct {
	mu      sync.RWMutex
	host    *relayPeer
	clients map[*relayPeer]struct{}
}

type Server struct {
	domain      string
	turnSecret  string
	jwtSecret   string
	store       *Store
	hub         *Hub
	authLimiter *RateLimiter
	upgrader    websocket.Upgrader

	relayMu    sync.RWMutex
	relayRooms map[string]*relayRoom
}

func NewServer(domain, turnSecret, jwtSecret string, store *Store) *Server {
	s := &Server{
		domain:      domain,
		turnSecret:  turnSecret,
		jwtSecret:   jwtSecret,
		store:       store,
		hub:         NewHub(),
		authLimiter: NewRateLimiter(30, 15),
		relayRooms:  make(map[string]*relayRoom),
	}
	s.upgrader = websocket.Upgrader{
		ReadBufferSize:  64 * 1024,
		WriteBufferSize: 256 * 1024,
		CheckOrigin:     s.checkOrigin,
	}
	return s
}

// Native desktop/mobile clients send no Origin header; browsers must match configured domain or localhost.
func (s *Server) checkOrigin(r *http.Request) bool {
	origin := strings.TrimSpace(r.Header.Get("Origin"))
	if origin == "" {
		return true
	}
	u, err := url.Parse(origin)
	if err != nil {
		return false
	}
	host := u.Hostname()
	return strings.EqualFold(host, s.domain) || host == "localhost" || host == "127.0.0.1"
}

func (s *Server) Routes() http.Handler {
	mux := http.NewServeMux()
	mux.HandleFunc("/", s.handleStaticE2EEWebShell)
	mux.HandleFunc("/healthz", s.handleHealthz)
	mux.HandleFunc("/api/v1/auth/register", s.handleAuthRegister)
	mux.HandleFunc("/api/v1/auth/login", s.handleAuthLogin)
	mux.HandleFunc("/api/v1/devices/register", s.handleDeviceRegister)
	mux.HandleFunc("/api/v1/devices", s.handleListDevices)
	mux.HandleFunc("/api/v1/devices/", s.handleDeviceSubRoutes)
	mux.HandleFunc("/api/v1/ice-servers", s.handleIceServers)
	mux.HandleFunc("/ws/v1", s.handleWebSocket)
	mux.HandleFunc("/ws/relay", s.handleRelayWS)
	mux.HandleFunc("/ws/e2ee", s.handleZeroKnowledgeE2EERelay)
	return mux
}

func (s *Server) handleStaticE2EEWebShell(w http.ResponseWriter, r *http.Request) {
	if r.URL.Path != "/" && r.URL.Path != "/index.html" {
		http.NotFound(w, r)
		return
	}
	candidates := []string{
		strings.TrimSpace(os.Getenv("UI_HTML_PATH")),
		"./index.html",
		"../../web_gateway/ui/index.html",
	}
	for _, p := range candidates {
		if p == "" {
			continue
		}
		if raw, err := os.ReadFile(p); err == nil && len(raw) > 0 {
			w.Header().Set("Content-Type", "text/html; charset=utf-8")
			w.Header().Set("Cache-Control", "no-store")
			_, _ = w.Write(raw)
			return
		}
	}
	writeJSON(w, http.StatusOK, map[string]string{
		"service": "RemoteDeck Zero-Knowledge E2EE & Signaling Relay",
		"status":  "ok",
	})
}

func decodeBoundedJSON(w http.ResponseWriter, r *http.Request, dst any) error {
	r.Body = http.MaxBytesReader(w, r.Body, maxHTTPBodyBytes)
	dec := json.NewDecoder(r.Body)
	return dec.Decode(dst)
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(v)
}

func (s *Server) bearerUserID(r *http.Request) (string, bool) {
	auth := r.Header.Get("Authorization")
	if !strings.HasPrefix(auth, "Bearer ") {
		return "", false
	}
	uid, err := verifyJWT(strings.TrimPrefix(auth, "Bearer "), s.jwtSecret)
	if err != nil {
		return "", false
	}
	return uid, true
}

func extractDeviceCredentials(r *http.Request) (string, string) {
	devID := strings.TrimSpace(r.Header.Get("X-Device-ID"))
	if devID == "" {
		devID = strings.TrimSpace(r.URL.Query().Get("device_id"))
	}
	devSecret := strings.TrimSpace(r.Header.Get("X-Device-Secret"))
	if devSecret == "" {
		devSecret = strings.TrimSpace(r.URL.Query().Get("device_secret"))
	}
	return devID, devSecret
}

func (s *Server) handleHealthz(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{
		"status":         "ok",
		"online_devices": s.hub.OnlineCount(),
		"ts":             time.Now().UnixMilli(),
	})
}

func (s *Server) handleAuthRegister(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	if !s.authLimiter.Allow(r) {
		writeJSON(w, http.StatusTooManyRequests, map[string]string{"error": "rate limit exceeded"})
		return
	}
	var req struct {
		Account  string `json:"account"`
		Password string `json:"password"`
	}
	if err := decodeBoundedJSON(w, r, &req); err != nil || len(req.Account) < 3 || len(req.Account) > 64 || len(req.Password) < 6 || len(req.Password) > 128 {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "invalid account or password (min 6 chars)"})
		return
	}
	s.store.mu.Lock()
	if _, exists := s.store.data.Users[req.Account]; exists {
		s.store.mu.Unlock()
		writeJSON(w, http.StatusConflict, map[string]string{"error": "account already exists"})
		return
	}
	s.store.mu.Unlock()

	salt := randomHex(16)
	pwHash := hashPassword(salt, req.Password)

	s.store.mu.Lock()
	defer s.store.mu.Unlock()
	if _, exists := s.store.data.Users[req.Account]; exists {
		writeJSON(w, http.StatusConflict, map[string]string{"error": "account already exists"})
		return
	}
	u := &UserRecord{
		UserID:       "usr_" + randomHex(8),
		Account:      req.Account,
		PasswordSalt: salt,
		PasswordHash: pwHash,
		CreatedAt:    time.Now().Unix(),
	}
	s.store.data.Users[req.Account] = u
	_ = s.store.saveLocked()

	token, _ := mintJWT(u.UserID, s.jwtSecret, 24*time.Hour)
	writeJSON(w, http.StatusCreated, map[string]any{
		"user_id":      u.UserID,
		"access_token": token,
	})
}

func (s *Server) handleAuthLogin(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	if !s.authLimiter.Allow(r) {
		writeJSON(w, http.StatusTooManyRequests, map[string]string{"error": "rate limit exceeded"})
		return
	}
	var req struct {
		Account  string `json:"account"`
		Password string `json:"password"`
	}
	if err := decodeBoundedJSON(w, r, &req); err != nil {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "bad json"})
		return
	}
	s.store.mu.RLock()
	u, ok := s.store.data.Users[req.Account]
	s.store.mu.RUnlock()
	if !ok || subtle.ConstantTimeCompare([]byte(hashPassword(u.PasswordSalt, req.Password)), []byte(u.PasswordHash)) != 1 {
		writeJSON(w, http.StatusUnauthorized, map[string]string{"error": "invalid credentials"})
		return
	}
	token, _ := mintJWT(u.UserID, s.jwtSecret, 24*time.Hour)
	writeJSON(w, http.StatusOK, map[string]any{
		"user_id":      u.UserID,
		"access_token": token,
	})
}

func (s *Server) handleDeviceRegister(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	if !s.authLimiter.Allow(r) {
		writeJSON(w, http.StatusTooManyRequests, map[string]string{"error": "rate limit exceeded"})
		return
	}
	var req struct {
		Alias         string   `json:"alias"`
		OSVersion     string   `json:"os_version"`
		Ed25519PubKey string   `json:"ed25519_pubkey"`
		MacAddr       string   `json:"mac_addr"`
		LanIPs        []string `json:"lan_ips"`
		LanSubnet     string   `json:"lan_subnet"`
	}
	if err := decodeBoundedJSON(w, r, &req); err != nil {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "bad json"})
		return
	}
	ownerUID, _ := s.bearerUserID(r)

	s.store.mu.Lock()
	defer s.store.mu.Unlock()
	// Prevent anonymous store bloat / disk DoS: cap total device records & prune stale unowned offline entries
	if len(s.store.data.Devices) >= 4096 {
		cutoff := time.Now().Add(-7 * 24 * time.Hour).Unix()
		for id, existing := range s.store.data.Devices {
			if existing.OwnerUserID == "" && existing.LastSeenAt < cutoff {
				if _, online := s.hub.Get(id); !online {
					delete(s.store.data.Devices, id)
				}
			}
		}
		if len(s.store.data.Devices) >= 8192 {
			writeJSON(w, http.StatusServiceUnavailable, map[string]string{"error": "device registry full"})
			return
		}
	}
	var deviceID string
	for {
		deviceID = randomNineDigitID()
		if _, exists := s.store.data.Devices[deviceID]; !exists {
			break
		}
	}
	dev := &DeviceRecord{
		DeviceID:      deviceID,
		DeviceSecret:  randomHex(24),
		OwnerUserID:   ownerUID,
		Alias:         req.Alias,
		OSVersion:     req.OSVersion,
		Ed25519PubKey: req.Ed25519PubKey,
		MacAddr:       req.MacAddr,
		LanIPs:        req.LanIPs,
		LanSubnet:     req.LanSubnet,
		LastSeenAt:    time.Now().Unix(),
	}
	s.store.data.Devices[deviceID] = dev
	_ = s.store.saveLocked()

	writeJSON(w, http.StatusCreated, map[string]any{
		"device_id":     dev.DeviceID,
		"device_secret": dev.DeviceSecret,
		"owner_user_id": dev.OwnerUserID,
	})
}

func (s *Server) handleListDevices(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	uid, ok := s.bearerUserID(r)
	if !ok {
		writeJSON(w, http.StatusUnauthorized, map[string]string{"error": "unauthorized"})
		return
	}
	type deviceView struct {
		DeviceID   string         `json:"device_id"`
		Alias      string         `json:"alias"`
		OSVersion  string         `json:"os_version"`
		Online     bool           `json:"online"`
		MacAddr    string         `json:"mac_addr,omitempty"`
		LanIPs     []string       `json:"lan_ips,omitempty"`
		LanSubnet  string         `json:"lan_subnet,omitempty"`
		Features   map[string]int `json:"features,omitempty"`
		LastSeenAt int64          `json:"last_seen_at"`
	}
	s.store.mu.RLock()
	list := make([]deviceView, 0)
	for _, d := range s.store.data.Devices {
		if d.OwnerUserID != uid {
			continue
		}
		_, online := s.hub.Get(d.DeviceID)
		list = append(list, deviceView{
			DeviceID:   d.DeviceID,
			Alias:      d.Alias,
			OSVersion:  d.OSVersion,
			Online:     online,
			MacAddr:    d.MacAddr,
			LanIPs:     d.LanIPs,
			LanSubnet:  d.LanSubnet,
			Features:   d.Features,
			LastSeenAt: d.LastSeenAt,
		})
	}
	s.store.mu.RUnlock()
	writeJSON(w, http.StatusOK, map[string]any{"devices": list})
}

func (s *Server) handleDeviceSubRoutes(w http.ResponseWriter, r *http.Request) {
	trimmed := strings.TrimPrefix(r.URL.Path, "/api/v1/devices/")
	parts := strings.Split(trimmed, "/")
	if len(parts) == 2 && parts[1] == "wol" && r.Method == http.MethodPost {
		s.handleWakeOnLan(w, r, parts[0])
		return
	}
	http.NotFound(w, r)
}

func (s *Server) handleWakeOnLan(w http.ResponseWriter, r *http.Request, targetDeviceID string) {
	uid, ok := s.bearerUserID(r)
	if !ok {
		writeJSON(w, http.StatusUnauthorized, map[string]string{"error": "unauthorized"})
		return
	}
	s.store.mu.RLock()
	target, exists := s.store.data.Devices[targetDeviceID]
	if !exists || target.OwnerUserID != uid {
		s.store.mu.RUnlock()
		writeJSON(w, http.StatusNotFound, map[string]string{"error": "device not found"})
		return
	}
	if target.MacAddr == "" || target.LanSubnet == "" {
		s.store.mu.RUnlock()
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "target device missing mac_addr or lan_subnet"})
		return
	}

	var helperID string
	for _, candidate := range s.store.data.Devices {
		if candidate.DeviceID == targetDeviceID || candidate.OwnerUserID != uid {
			continue
		}
		if candidate.LanSubnet == target.LanSubnet {
			if _, online := s.hub.Get(candidate.DeviceID); online {
				helperID = candidate.DeviceID
				break
			}
		}
	}
	mac := target.MacAddr
	subnet := target.LanSubnet
	s.store.mu.RUnlock()

	if helperID == "" {
		writeJSON(w, http.StatusServiceUnavailable, map[string]string{
			"error": "no online helper peer found on the same LAN subnet",
		})
		return
	}
	helperConn, ok := s.hub.Get(helperID)
	if !ok {
		writeJSON(w, http.StatusServiceUnavailable, map[string]string{"error": "helper peer went offline"})
		return
	}
	payload, _ := json.Marshal(map[string]string{
		"target_device_id": targetDeviceID,
		"target_mac":       mac,
		"lan_subnet":       subnet,
	})
	_ = helperConn.WriteJSON(Envelope{
		Type:      "device.wol_dispatch",
		ToDevice:  helperID,
		Timestamp: time.Now().UnixMilli(),
		Payload:   payload,
	})
	writeJSON(w, http.StatusAccepted, map[string]any{
		"status":           "dispatched",
		"helper_device_id": helperID,
		"target_mac":       mac,
	})
}

func (s *Server) handleIceServers(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	subject, ok := s.authenticateDeviceOrUser(r)
	if !ok {
		writeJSON(w, http.StatusUnauthorized, map[string]string{"error": "unauthorized"})
		return
	}
	const ttlSec int64 = 3600
	user, cred := GenerateTurnCredentials(subject, s.turnSecret, ttlSec, time.Now().Unix())
	writeJSON(w, http.StatusOK, map[string]any{
		"ttl": ttlSec,
		"ice_servers": []map[string]any{
			{
				"urls": []string{fmt.Sprintf("stun:%s:3478", s.domain)},
			},
			{
				"urls": []string{
					fmt.Sprintf("turn:%s:3478?transport=udp", s.domain),
					fmt.Sprintf("turn:%s:3478?transport=tcp", s.domain),
					fmt.Sprintf("turns:%s:5349?transport=tcp", s.domain),
				},
				"username":   user,
				"credential": cred,
			},
		},
	})
}

func (s *Server) authenticateDeviceOrUser(r *http.Request) (string, bool) {
	if uid, ok := s.bearerUserID(r); ok {
		return uid, true
	}
	devID, devSecret := extractDeviceCredentials(r)
	if devID == "" || devSecret == "" {
		return "", false
	}
	s.store.mu.RLock()
	dev, ok := s.store.data.Devices[devID]
	s.store.mu.RUnlock()
	if !ok || subtle.ConstantTimeCompare([]byte(dev.DeviceSecret), []byte(devSecret)) != 1 {
		return "", false
	}
	return devID, true
}

func (s *Server) handleWebSocket(w http.ResponseWriter, r *http.Request) {
	devID, devSecret := extractDeviceCredentials(r)
	if devID == "" {
		http.Error(w, "missing device_id", http.StatusBadRequest)
		return
	}

	authedUser := ""
	if uid, ok := s.bearerUserID(r); ok {
		authedUser = uid
	} else if tok := r.URL.Query().Get("token"); tok != "" {
		if uid, err := verifyJWT(tok, s.jwtSecret); err == nil {
			authedUser = uid
		}
	}

	s.store.mu.RLock()
	dev, exists := s.store.data.Devices[devID]
	s.store.mu.RUnlock()
	if !exists {
		http.Error(w, "unknown device", http.StatusUnauthorized)
		return
	}

	// SECURITY FIX: Unowned devices (OwnerUserID == "") MUST authenticate via device_secret
	// and can NEVER be claimed or hijacked merely by presenting another user's JWT!
	secretOK := devSecret != "" && subtle.ConstantTimeCompare([]byte(dev.DeviceSecret), []byte(devSecret)) == 1
	ownerOK := authedUser != "" && dev.OwnerUserID != "" && dev.OwnerUserID == authedUser
	if !secretOK && !ownerOK {
		http.Error(w, "unauthorized", http.StatusUnauthorized)
		return
	}

	ws, err := s.upgrader.Upgrade(w, r, nil)
	if err != nil {
		return
	}
	ws.SetReadLimit(maxWSMessageSize)

	client := &ClientConn{
		deviceID: devID,
		userID:   dev.OwnerUserID,
		ws:       ws,
	}
	s.hub.Register(client)
	defer func() {
		s.hub.Unregister(client)
		_ = ws.Close()
	}()

	const readTimeout = 65 * time.Second
	_ = ws.SetReadDeadline(time.Now().Add(readTimeout))

	for {
		_, raw, err := ws.ReadMessage()
		if err != nil {
			break
		}
		_ = ws.SetReadDeadline(time.Now().Add(readTimeout))

		var env Envelope
		if err := json.Unmarshal(raw, &env); err != nil {
			continue
		}

		switch env.Type {
		case "ping":
			_ = client.WriteJSON(Envelope{
				Type:      "pong",
				Seq:       env.Seq,
				Timestamp: time.Now().UnixMilli(),
			})
		case "device.online":
			var p OnlinePayload
			if json.Unmarshal(env.Payload, &p) == nil && len(p.LanIPs) <= 16 && len(p.Features) <= 64 {
				s.store.mu.Lock()
				if d, ok := s.store.data.Devices[devID]; ok {
					if len(p.LanIPs) > 0 {
						d.LanIPs = p.LanIPs
					}
					if p.LanSubnet != "" {
						d.LanSubnet = p.LanSubnet
					}
					if p.MacAddr != "" {
						d.MacAddr = p.MacAddr
					}
					if len(p.Features) > 0 {
						d.Features = p.Features
					}
					d.LastSeenAt = time.Now().Unix()
					_ = s.store.saveLocked()
				}
				s.store.mu.Unlock()
			}
		default:
			if env.ToDevice == "" {
				continue
			}
			// SECURITY FIX: Enforce strict ownership isolation before forwarding signaling envelopes
			// and never leak online/offline presence to unauthorized callers.
			s.store.mu.RLock()
			targetDev, targetExists := s.store.data.Devices[env.ToDevice]
			var targetOwner string
			if targetExists {
				targetOwner = targetDev.OwnerUserID
			}
			s.store.mu.RUnlock()

			authorized := false
			if targetExists {
				if targetOwner != "" {
					authorized = (client.userID != "" && client.userID == targetOwner)
				} else {
					// Standalone unowned devices only accept replies within an active session or self-owned context
					authorized = (client.userID == "" && env.SessionID != "")
				}
			}
			if !authorized {
				rejectPayload, _ := json.Marshal(map[string]string{
					"code":    "403_FORBIDDEN",
					"message": "not authorized for target device",
				})
				_ = client.WriteJSON(Envelope{
					Type:       "session.reject",
					SessionID:  env.SessionID,
					FromDevice: env.ToDevice,
					ToDevice:   devID,
					Timestamp:  time.Now().UnixMilli(),
					Payload:    rejectPayload,
				})
				continue
			}

			env.FromDevice = devID
			env.Timestamp = time.Now().UnixMilli()
			safeRaw, _ := json.Marshal(env)

			target, online := s.hub.Get(env.ToDevice)
			if !online || target.WriteRaw(safeRaw) != nil {
				rejectPayload, _ := json.Marshal(map[string]string{
					"code":    "404_OFFLINE",
					"message": "target device offline or unreachable",
				})
				_ = client.WriteJSON(Envelope{
					Type:       "session.reject",
					SessionID:  env.SessionID,
					FromDevice: env.ToDevice,
					ToDevice:   devID,
					Timestamp:  time.Now().UnixMilli(),
					Payload:    rejectPayload,
				})
			}
		}
	}
}

// ==================== OpenUU-Style 443 WSS Binary Relay ====================

func (s *Server) getOrCreateRelayRoom(deviceID string) *relayRoom {
	s.relayMu.Lock()
	defer s.relayMu.Unlock()
	r, ok := s.relayRooms[deviceID]
	if !ok {
		r = &relayRoom{clients: make(map[*relayPeer]struct{})}
		s.relayRooms[deviceID] = r
	}
	return r
}

func (s *Server) cleanupRelayRoomIfEmpty(deviceID string, r *relayRoom) {
	s.relayMu.Lock()
	defer s.relayMu.Unlock()
	r.mu.RLock()
	empty := r.host == nil && len(r.clients) == 0
	r.mu.RUnlock()
	if empty && s.relayRooms[deviceID] == r {
		delete(s.relayRooms, deviceID)
	}
}

// handleRelayWS relays binary WebCodecs video & input frames over standard HTTPS/WSS port 443
// when P2P UDP hole-punching is blocked by strict symmetric NAT / enterprise firewalls.
func (s *Server) handleRelayWS(w http.ResponseWriter, r *http.Request) {
	devID := strings.TrimSpace(r.Header.Get("X-Device-ID"))
	if devID == "" {
		devID = strings.TrimSpace(r.URL.Query().Get("device_id"))
	}
	devSecret := strings.TrimSpace(r.Header.Get("X-Device-Secret"))
	if devSecret == "" {
		devSecret = strings.TrimSpace(r.URL.Query().Get("device_secret"))
	}
	role := strings.TrimSpace(r.URL.Query().Get("role"))
	if role != "host" && role != "client" {
		http.Error(w, "invalid role", http.StatusBadRequest)
		return
	}

	authedUser, _ := s.bearerUserID(r)
	if authedUser == "" {
		if qTok := strings.TrimSpace(r.URL.Query().Get("token")); qTok != "" {
			if sub, err := verifyJWT(qTok, s.jwtSecret); err == nil {
				authedUser = sub
			}
		}
	}

	s.store.mu.RLock()
	dev, exists := s.store.data.Devices[devID]
	s.store.mu.RUnlock()
	if !exists {
		http.Error(w, "device not found", http.StatusUnauthorized)
		return
	}

	secretOK := devSecret != "" && subtle.ConstantTimeCompare([]byte(dev.DeviceSecret), []byte(devSecret)) == 1
	ownerOK := authedUser != "" && dev.OwnerUserID != "" && dev.OwnerUserID == authedUser
	if role == "host" && !secretOK {
		http.Error(w, "host requires device_secret", http.StatusUnauthorized)
		return
	}
	if role == "client" && !secretOK && !ownerOK {
		http.Error(w, "unauthorized", http.StatusUnauthorized)
		return
	}

	ws, err := s.upgrader.Upgrade(w, r, nil)
	if err != nil {
		return
	}
	ws.SetReadLimit(5632 * 1024) // 5.5 MB max single 4K IDR frame

	peer := &relayPeer{ws: ws}
	room := s.getOrCreateRelayRoom(devID)

	if role == "host" {
		room.mu.Lock()
		old := room.host
		room.host = peer
		room.mu.Unlock()
		if old != nil && old != peer {
			_ = old.ws.Close()
		}
	} else {
		room.mu.Lock()
		room.clients[peer] = struct{}{}
		room.mu.Unlock()
	}

	defer func() {
		room.mu.Lock()
		if role == "host" && room.host == peer {
			room.host = nil
		} else {
			delete(room.clients, peer)
		}
		room.mu.Unlock()
		_ = ws.Close()
		s.cleanupRelayRoomIfEmpty(devID, room)
	}()

	const idleTimeout = 90 * time.Second
	_ = ws.SetReadDeadline(time.Now().Add(idleTimeout))
	for {
		mt, data, err := ws.ReadMessage()
		if err != nil {
			return
		}
		_ = ws.SetReadDeadline(time.Now().Add(idleTimeout))

		if role == "host" {
			room.mu.RLock()
			targets := make([]*relayPeer, 0, len(room.clients))
			for c := range room.clients {
				targets = append(targets, c)
			}
			room.mu.RUnlock()
			for _, c := range targets {
				_ = c.WriteMessage(mt, data)
			}
		} else {
			room.mu.RLock()
			h := room.host
			room.mu.RUnlock()
			if h != nil {
				_ = h.WriteMessage(mt, data)
			}
		}
	}
}

// handleZeroKnowledgeE2EERelay implements Alma-style zero-knowledge hash-routed E2EE relay (/ws/e2ee?room=<sha256_hash>&role=host|client).
// The relay stores zero secrets on disk and forwards only opaque 0xEE AES-256-GCM ciphertext frames.
func (s *Server) handleZeroKnowledgeE2EERelay(w http.ResponseWriter, r *http.Request) {
	roomHash := strings.TrimSpace(r.URL.Query().Get("room"))
	role := strings.TrimSpace(r.URL.Query().Get("role"))
	if len(roomHash) < 16 || len(roomHash) > 64 || (role != "host" && role != "client") {
		http.Error(w, "invalid room or role", http.StatusBadRequest)
		return
	}
	for i := 0; i < len(roomHash); i++ {
		ch := roomHash[i]
		if !((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F')) {
			http.Error(w, "invalid room hash", http.StatusBadRequest)
			return
		}
	}
	// E2EE rooms allow cross-origin browser clients because security is enforced cryptographically by AES-256-GCM (#key fragment)
	e2eeUpgrader := websocket.Upgrader{
		ReadBufferSize:  64 * 1024,
		WriteBufferSize: 512 * 1024,
		CheckOrigin:     func(*http.Request) bool { return true },
	}
	ws, err := e2eeUpgrader.Upgrade(w, r, nil)
	if err != nil {
		return
	}
	ws.SetReadLimit(5632 * 1024)

	roomKey := "e2ee:" + strings.ToLower(roomHash)
	peer := &relayPeer{ws: ws}
	room := s.getOrCreateRelayRoom(roomKey)

	if role == "host" {
		room.mu.Lock()
		old := room.host
		room.host = peer
		room.mu.Unlock()
		if old != nil && old != peer {
			_ = old.ws.Close()
		}
	} else {
		room.mu.Lock()
		room.clients[peer] = struct{}{}
		room.mu.Unlock()
	}

	defer func() {
		var hostToNotify *relayPeer
		room.mu.Lock()
		if role == "host" && room.host == peer {
			room.host = nil
		} else {
			delete(room.clients, peer)
			if len(room.clients) == 0 && room.host != nil {
				hostToNotify = room.host
			}
		}
		room.mu.Unlock()
		if hostToNotify != nil {
			_ = hostToNotify.WriteMessage(websocket.TextMessage, []byte(`{"relay":"peer_left"}`))
		}
		_ = ws.Close()
		s.cleanupRelayRoomIfEmpty(roomKey, room)
	}()

	const idleTimeout = 120 * time.Second
	_ = ws.SetReadDeadline(time.Now().Add(idleTimeout))
	ws.SetPingHandler(func(appData string) error {
		_ = ws.SetReadDeadline(time.Now().Add(idleTimeout))
		return peer.WriteMessage(websocket.PongMessage, []byte(appData))
	})

	for {
		mt, data, err := ws.ReadMessage()
		if err != nil {
			return
		}
		_ = ws.SetReadDeadline(time.Now().Add(idleTimeout))
		// Strictly enforce opaque E2EE binary frames (0xEE magic) between peers
		if mt != websocket.BinaryMessage || len(data) < 30 || data[0] != 0xEE {
			continue
		}
		if role == "host" {
			room.mu.RLock()
			targets := make([]*relayPeer, 0, len(room.clients))
			for c := range room.clients {
				targets = append(targets, c)
			}
			room.mu.RUnlock()
			for _, c := range targets {
				_ = c.WriteMessage(websocket.BinaryMessage, data)
			}
		} else {
			room.mu.RLock()
			h := room.host
			room.mu.RUnlock()
			if h != nil {
				_ = h.WriteMessage(websocket.BinaryMessage, data)
			}
		}
	}
}

func validateProductionSecret(name, val string, devMode bool) {
	if devMode {
		return
	}
	if len(val) < 32 || strings.Contains(val, "replace_with_") || strings.Contains(val, "change-me") {
		log.Fatalf("[SECURITY FATAL] %s must be >= 32 random chars in production (or pass -dev for local testing)", name)
	}
}

func main() {
	devFlag := flag.Bool("dev", os.Getenv("REMOTEDECK_DEV") == "1", "Allow local dev fallback secrets")
	flag.Parse()

	domain := envOrDefault("RTC_DOMAIN", "localhost")
	turnSecret := envOrDefault("TURN_SHARED_SECRET", "")
	jwtSecret := envOrDefault("JWT_SECRET", "")
	if *devFlag {
		if turnSecret == "" {
			turnSecret = "dev-local-only-turn-secret-not-for-prod"
		}
		if jwtSecret == "" {
			jwtSecret = "dev-local-only-jwt-secret-not-for-prod"
		}
	}
	validateProductionSecret("TURN_SHARED_SECRET", turnSecret, *devFlag)
	validateProductionSecret("JWT_SECRET", jwtSecret, *devFlag)

	dataPath := envOrDefault("DATA_PATH", "./data/store.json")
	addr := envOrDefault("LISTEN_ADDR", ":8080")

	store := NewStore(dataPath)
	srv := NewServer(domain, turnSecret, jwtSecret, store)

	httpSrv := &http.Server{
		Addr:              addr,
		Handler:           srv.Routes(),
		ReadHeaderTimeout: 5 * time.Second,
		IdleTimeout:       60 * time.Second,
	}

	log.Printf("[RemoteDeck Signaling] listening on %s (domain=%s, dev=%v)", addr, domain, *devFlag)
	if err := httpSrv.ListenAndServe(); err != nil && !errors.Is(err, http.ErrServerClosed) {
		log.Fatal(err)
	}
}

func envOrDefault(k, fallback string) string {
	if v := strings.TrimSpace(os.Getenv(k)); v != "" {
		return v
	}
	return fallback
}
