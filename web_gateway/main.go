package main

import (
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"crypto/subtle"
	"crypto/tls"
	"embed"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"flag"
	"fmt"
	"log"
	"math/big"
	"net"
	"net/http"
	"net/url"
	"os"
	"os/exec"
	"os/signal"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"syscall"
	"time"

	"github.com/gorilla/websocket"
)

//go:embed ui/index.html
var embeddedUI embed.FS

// ==================== PIN Auth & Anti-Brute-Force ====================

type pinLimiter struct {
	mu       sync.Mutex
	failures map[string][]time.Time
}

func newPinLimiter() *pinLimiter {
	return &pinLimiter{failures: make(map[string][]time.Time)}
}

func clientIP(r *http.Request) string {
	host, _, err := net.SplitHostPort(r.RemoteAddr)
	if err != nil {
		return r.RemoteAddr
	}
	return host
}

func isLoopbackRequest(r *http.Request) bool {
	ip := net.ParseIP(clientIP(r))
	return ip != nil && ip.IsLoopback()
}

func (l *pinLimiter) IsLocked(ip string) bool {
	l.mu.Lock()
	defer l.mu.Unlock()
	cutoff := time.Now().Add(-5 * time.Minute)
	kept := l.failures[ip][:0]
	for _, ts := range l.failures[ip] {
		if ts.After(cutoff) {
			kept = append(kept, ts)
		}
	}
	l.failures[ip] = kept
	return len(kept) >= 5
}

func (l *pinLimiter) RecordFail(ip string) {
	l.mu.Lock()
	defer l.mu.Unlock()
	l.failures[ip] = append(l.failures[ip], time.Now())
}

func (l *pinLimiter) Clear(ip string) {
	l.mu.Lock()
	defer l.mu.Unlock()
	delete(l.failures, ip)
}

func randomSixDigitPIN() string {
	n, err := rand.Int(rand.Reader, big.NewInt(900000))
	if err != nil {
		return "284916"
	}
	return fmt.Sprintf("%06d", n.Int64()+100000)
}

func randomSecretHex(nBytes int) string {
	b := make([]byte, nBytes)
	_, _ = rand.Read(b)
	return hex.EncodeToString(b)
}

// ==================== Browser WS Hub (Video + Audio + Cursor + Alma Terminal + E2EE) ====================

type wsClient struct {
	conn        *websocket.Conn
	videoCh     chan []byte
	audioCh     chan []byte
	cursorCh    chan []byte
	textCh      chan []byte
	awaitingIDR atomic.Bool
	videoOn     atomic.Bool
	audioOn     atomic.Bool
	closeOnce   sync.Once
	done        chan struct{}
}

func (c *wsClient) Close() {
	c.closeOnce.Do(func() {
		close(c.done)
		_ = c.conn.Close()
	})
}

type Gateway struct {
	bridge    *HostBridge
	exeDir    string
	terms     *TermManager
	e2eeSup   *E2EERelaySupervisor
	e2eeCfg   *E2EEConfig
	pin       string
	pairToken string
	cookieKey []byte
	caCertPEM []byte
	hostname  string
	httpsPort int
	httpPort  int
	limiter   *pinLimiter
	upgrader  websocket.Upgrader

	mu        sync.RWMutex
	clients   map[*wsClient]struct{}
	lastCodec string
	hostMuted bool
	privacyOn bool
	lastCur   [6]byte
	hasCur    bool
}

func loadOrCreateSecretFile(path string, gen func() string) string {
	if raw, err := os.ReadFile(path); err == nil {
		if s := strings.TrimSpace(string(raw)); len(s) >= 6 {
			return s
		}
	}
	val := gen()
	_ = os.MkdirAll(filepath.Dir(path), 0o700)
	_ = os.WriteFile(path, []byte(val), 0o600)
	return val
}

func derivePairToken(pin string, cookieKey []byte) string {
	mac := hmac.New(sha256.New, cookieKey)
	mac.Write([]byte("qr-pair-v1|" + pin))
	return hex.EncodeToString(mac.Sum(nil))[:20]
}

func NewGateway(bridge *HostBridge, exeDir string, pin string, cookieKey []byte, caCertPEM []byte, httpsPort, httpPort int) *Gateway {
	hn, _ := os.Hostname()
	if hn == "" {
		hn = "C28"
	}
	gw := &Gateway{
		bridge:    bridge,
		exeDir:    exeDir,
		pin:       pin,
		pairToken: derivePairToken(pin, cookieKey),
		cookieKey: cookieKey,
		caCertPEM: caCertPEM,
		hostname:  hn,
		httpsPort: httpsPort,
		httpPort:  httpPort,
		limiter:   newPinLimiter(),
		clients:   make(map[*wsClient]struct{}),
		lastCodec: "avc1.640034",
	}
	gw.upgrader = websocket.Upgrader{
		ReadBufferSize:  64 * 1024,
		WriteBufferSize: 512 * 1024,
		CheckOrigin: func(r *http.Request) bool {
			origin := strings.TrimSpace(r.Header.Get("Origin"))
			if origin == "" {
				return true
			}
			u, err := url.Parse(origin)
			if err != nil {
				return false
			}
			return strings.EqualFold(u.Host, r.Host)
		},
	}

	gw.terms = NewTermManager(
		exeDir,
		func(sessionID string, chunk string) {
			gw.broadcastJSON(map[string]any{"type": "termOut", "id": sessionID, "data": chunk})
		},
		func(info TermSessionInfo, alertReason string) {
			gw.broadcastJSON(map[string]any{
				"type":    "termState",
				"session": info,
				"alert":   alertReason,
			})
		},
	)

	bridge.stateMu.Lock()
	bridge.onVideo = gw.broadcastVideo
	bridge.onAudio = gw.broadcastAudio
	bridge.onCursor = gw.broadcastCursor
	bridge.onPrivacy = func(enabled bool) {
		gw.mu.Lock()
		gw.privacyOn = enabled
		gw.mu.Unlock()
		gw.broadcastJSON(map[string]any{"type": "privacyState", "enabled": enabled})
	}
	bridge.onDisplays = func(list []DisplayInfo, active uint32) {
		gw.broadcastJSON(map[string]any{"type": "displays", "displays": list, "activeDisplay": active})
	}
	bridge.onWindows = func(list []WindowInfo, active uint64) {
		gw.broadcastJSON(map[string]any{"type": "windows", "windows": list, "activeWindow": fmt.Sprintf("%d", active)})
	}
	bridge.onClipboard = func(text string) {
		gw.broadcastJSON(map[string]any{"type": "clipboard", "text": text})
	}
	bridge.stateMu.Unlock()

	go gw.keepaliveLoop()
	return gw
}

func (g *Gateway) registerAndPrimeClient(c *wsClient) {
	c.videoOn.Store(true)
	g.mu.Lock()
	g.clients[c] = struct{}{}
	codec := g.lastCodec
	hasCur := g.hasCur
	curSnap := g.lastCur
	priv := g.privacyOn
	muted := g.hostMuted
	g.mu.Unlock()

	if hasCur {
		initCur := append([]byte{0x03}, curSnap[:]...)
		select {
		case c.cursorCh <- initCur:
		default:
		}
	}

	g.bridge.SendPing()
	g.bridge.SendDisplayListReq()
	g.bridge.SendWindowListReq()
	g.bridge.SendForceKeyFrame()

	initMeta, _ := json.Marshal(map[string]any{
		"type":         "ready",
		"hostname":     g.hostname,
		"codec":        codec,
		"privacyOn":    priv,
		"hostMuted":    muted,
		"termSessions": g.terms.ListSessions(),
	})
	select {
	case c.textCh <- initMeta:
	default:
	}
}

func (g *Gateway) unregisterClient(c *wsClient) {
	g.mu.Lock()
	_, existed := g.clients[c]
	delete(g.clients, c)
	remaining := len(g.clients)
	g.mu.Unlock()
	if existed && remaining == 0 {
		g.bridge.SendHostMute(false)
		g.bridge.SendSwitchWindow(0)
		g.mu.Lock()
		g.hostMuted = false
		g.mu.Unlock()
	}
}

func (g *Gateway) signTrustCookie(deviceID string, expUnix int64) string {
	payload := fmt.Sprintf("%s|%d", deviceID, expUnix)
	mac := hmac.New(sha256.New, g.cookieKey)
	mac.Write([]byte(payload))
	return payload + "|" + hex.EncodeToString(mac.Sum(nil))
}

func (g *Gateway) verifyTrustCookie(val string) bool {
	parts := strings.Split(val, "|")
	if len(parts) != 3 {
		return false
	}
	exp, err := strconv.ParseInt(parts[1], 10, 64)
	if err != nil || time.Now().Unix() > exp {
		return false
	}
	expected := g.signTrustCookie(parts[0], exp)
	return subtle.ConstantTimeCompare([]byte(expected), []byte(val)) == 1
}

func (g *Gateway) issueTrustCookie(w http.ResponseWriter, r *http.Request, ttl time.Duration) {
	exp := time.Now().Add(ttl).Unix()
	token := g.signTrustCookie(randomSecretHex(8), exp)
	http.SetCookie(w, &http.Cookie{
		Name:     "rd_trust",
		Value:    token,
		Path:     "/",
		HttpOnly: true,
		SameSite: http.SameSiteLaxMode,
		Secure:   r.TLS != nil,
		MaxAge:   int(ttl.Seconds()),
	})
}

func (g *Gateway) isAuthenticated(r *http.Request) bool {
	if ck, err := r.Cookie("rd_trust"); err == nil && g.verifyTrustCookie(ck.Value) {
		return true
	}
	return false
}

func (g *Gateway) keepaliveLoop() {
	ticker := time.NewTicker(1500 * time.Millisecond)
	defer ticker.Stop()
	for range ticker.C {
		g.mu.RLock()
		count := len(g.clients)
		codec := g.lastCodec
		g.mu.RUnlock()
		if count == 0 {
			continue
		}
		g.bridge.SendPing()
		rttMs := float64(g.bridge.lastRtt.Load()) / 1000.0
		g.broadcastJSON(map[string]any{
			"type":  "stats",
			"rttMs": rttMs,
			"codec": codec,
		})
	}
}

func (g *Gateway) broadcastVideo(f VideoFrame) {
	if len(f.Data) == 0 {
		return
	}
	packet := make([]byte, 10+len(f.Data))
	packet[0] = 0x01
	var fl uint8
	if f.IsKeyFrame {
		fl |= 1
	}
	if f.IsHevc {
		fl |= 2
	}
	packet[1] = fl
	binary.LittleEndian.PutUint64(packet[2:10], f.Timestamp)
	copy(packet[10:], f.Data)

	g.mu.Lock()
	if f.CodecStr != "" && f.CodecStr != g.lastCodec {
		g.lastCodec = f.CodecStr
	}
	clients := make([]*wsClient, 0, len(g.clients))
	for c := range g.clients {
		if c.videoOn.Load() {
			clients = append(clients, c)
		}
	}
	g.mu.Unlock()

	needFreshIDR := false
	for _, c := range clients {
		if c.awaitingIDR.Load() && !f.IsKeyFrame {
			continue
		}
		if f.IsKeyFrame {
			c.awaitingIDR.Store(false)
		}
		select {
		case c.videoCh <- packet:
		default:
			for {
				select {
				case <-c.videoCh:
				default:
					goto drained
				}
			}
		drained:
			if f.IsKeyFrame {
				c.awaitingIDR.Store(false)
				select {
				case c.videoCh <- packet:
				default:
				}
			} else {
				c.awaitingIDR.Store(true)
				needFreshIDR = true
			}
		}
	}
	if needFreshIDR {
		g.bridge.SendForceKeyFrame()
	}
}

func (g *Gateway) broadcastAudio(pcmPayload []byte) {
	pkt := make([]byte, 1+len(pcmPayload))
	pkt[0] = 0x02
	copy(pkt[1:], pcmPayload)

	g.mu.RLock()
	clients := make([]*wsClient, 0, len(g.clients))
	for c := range g.clients {
		if c.audioOn.Load() {
			clients = append(clients, c)
		}
	}
	g.mu.RUnlock()

	for _, c := range clients {
		select {
		case c.audioCh <- pkt:
		default:
			select {
			case <-c.audioCh:
			default:
			}
			select {
			case c.audioCh <- pkt:
			default:
			}
		}
	}
}

func (g *Gateway) broadcastCursor(vis, shape uint8, nx, ny uint16) {
	var pkt [7]byte
	pkt[0] = 0x03
	pkt[1] = vis
	pkt[2] = shape
	binary.LittleEndian.PutUint16(pkt[3:5], nx)
	binary.LittleEndian.PutUint16(pkt[5:7], ny)
	msg := append([]byte(nil), pkt[:]...)

	g.mu.Lock()
	copy(g.lastCur[:], pkt[1:7])
	g.hasCur = true
	clients := make([]*wsClient, 0, len(g.clients))
	for c := range g.clients {
		if c.videoOn.Load() {
			clients = append(clients, c)
		}
	}
	g.mu.Unlock()

	for _, c := range clients {
		select {
		case <-c.cursorCh:
		default:
		}
		select {
		case c.cursorCh <- msg:
		default:
		}
	}
}

func (g *Gateway) broadcastJSON(v any) {
	raw, err := json.Marshal(v)
	if err != nil {
		return
	}
	g.mu.RLock()
	clients := make([]*wsClient, 0, len(g.clients))
	for c := range g.clients {
		clients = append(clients, c)
	}
	g.mu.RUnlock()
	for _, c := range clients {
		select {
		case c.textCh <- raw:
		default:
		}
	}
}

func (g *Gateway) sendClientJSON(c *wsClient, v any) {
	if c == nil {
		return
	}
	raw, err := json.Marshal(v)
	if err != nil {
		return
	}
	select {
	case c.textCh <- raw:
	default:
	}
}

func (g *Gateway) primaryLanIP() string {
	if phys := detectPhysicalLanIPs(); len(phys) > 0 {
		return phys[0].String()
	}
	for _, ip := range detectLanIPs() {
		v4 := ip.To4()
		if v4 != nil && !v4.IsLoopback() {
			return v4.String()
		}
	}
	return "127.0.0.1"
}

func (g *Gateway) Routes() http.Handler {
	mux := http.NewServeMux()
	mux.HandleFunc("/", g.handleIndex)
	mux.HandleFunc("/pair", g.handleLocalPairPage)
	mux.HandleFunc("/api/local/relay", g.handleLocalRelayConfig)
	mux.HandleFunc("/RemoteDeck-CA.crt", g.handleRootCADownload)
	mux.HandleFunc("/api/info", g.handleInfo)
	mux.HandleFunc("/api/auth", g.handleAuth)
	mux.HandleFunc("/api/windows", g.handleWindows)
	mux.HandleFunc("/api/displays", g.handleDisplays)
	mux.HandleFunc("/api/clipboard", g.handleClipboard)
	mux.HandleFunc("/ws/stream", g.handleStreamWS)
	return mux
}

func (g *Gateway) handleIndex(w http.ResponseWriter, r *http.Request) {
	if r.URL.Path != "/" && r.URL.Path != "/index.html" {
		http.NotFound(w, r)
		return
	}
	if pairQ := strings.TrimSpace(r.URL.Query().Get("pair")); pairQ != "" {
		if subtle.ConstantTimeCompare([]byte(pairQ), []byte(g.pairToken)) == 1 {
			g.issueTrustCookie(w, r, 30*24*time.Hour)
			http.Redirect(w, r, "/", http.StatusFound)
			return
		}
	}

	var data []byte
	var err error
	devUI := filepath.Clean(filepath.Join(g.exeDir, "..", "..", "..", "web_gateway", "ui", "index.html"))
	if raw, errDisk := os.ReadFile(devUI); errDisk == nil && len(raw) > 0 {
		data = raw
	} else {
		data, err = embeddedUI.ReadFile("ui/index.html")
	}
	if err != nil || len(data) == 0 {
		http.Error(w, "ui missing", http.StatusInternalServerError)
		return
	}
	w.Header().Set("Content-Type", "text/html; charset=utf-8")
	w.Header().Set("Cache-Control", "no-store")
	_, _ = w.Write(data)
}

func (g *Gateway) handleRootCADownload(w http.ResponseWriter, r *http.Request) {
	if len(g.caCertPEM) == 0 {
		http.NotFound(w, r)
		return
	}
	w.Header().Set("Content-Type", "application/x-x509-ca-cert")
	w.Header().Set("Content-Disposition", `attachment; filename="RemoteDeck-CA.crt"`)
	_, _ = w.Write(g.caCertPEM)
}

func (g *Gateway) handleLocalRelayConfig(w http.ResponseWriter, r *http.Request) {
	if !isLoopbackRequest(r) {
		http.Error(w, "restricted to localhost", http.StatusForbidden)
		return
	}
	if g.e2eeSup == nil {
		writeJSON(w, http.StatusServiceUnavailable, map[string]string{"error": "E2EE supervisor unavailable"})
		return
	}
	if r.Method == http.MethodPost {
		var req struct {
			RelayURL string `json:"relayUrl"`
		}
		if err := json.NewDecoder(http.MaxBytesReader(w, r.Body, 4096)).Decode(&req); err != nil {
			writeJSON(w, http.StatusBadRequest, map[string]string{"error": "bad json"})
			return
		}
		if err := g.e2eeSup.SetRelayURL(req.RelayURL); err != nil {
			writeJSON(w, http.StatusBadRequest, map[string]string{"error": err.Error()})
			return
		}
	}
	base, link, connected, lastErr := g.e2eeSup.ShareLink()
	qr := ""
	if link != "" && len(link) <= 192 {
		qr = RenderQRSVG(link)
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"relayUrl":  base,
		"shareLink": link,
		"qrSvg":     qr,
		"connected": connected,
		"lastErr":   lastErr,
	})
}

func (g *Gateway) handleLocalPairPage(w http.ResponseWriter, r *http.Request) {
	if !isLoopbackRequest(r) {
		http.Error(w, "pair page is restricted to local host PC", http.StatusForbidden)
		return
	}
	lanIP := g.primaryLanIP()
	httpsURL := fmt.Sprintf("https://%s:%d", lanIP, g.httpsPort)
	lanQR := RenderQRSVG(fmt.Sprintf("%s/?pair=%s", httpsURL, g.pairToken))
	pinFmt := g.pin
	if len(pinFmt) == 6 {
		pinFmt = pinFmt[:3] + " " + pinFmt[3:]
	}

	page := fmt.Sprintf(`<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="UTF-8"/>
<meta name="viewport" content="width=device-width,initial-scale=1"/>
<title>RemoteDeck — %s</title>
<style>
  *{box-sizing:border-box}
  body{margin:0;min-height:100vh;display:flex;align-items:center;justify-content:center;background:#09090B;color:#FAFAFA;font-family:-apple-system,BlinkMacSystemFont,"SF Pro Display","Segoe UI","PingFang SC","HarmonyOS Sans SC",sans-serif;padding:20px;-webkit-font-smoothing:antialiased}
  .card{width:100%%;max-width:376px;background:#141417;border:1px solid rgba(255,255,255,.08);border-radius:24px;padding:26px 24px 24px;text-align:center;box-shadow:0 24px 64px rgba(0,0,0,.6)}
  .status{display:inline-flex;align-items:center;gap:7px;font-size:12px;color:#A1A1AA;margin-bottom:6px}
  .status i{width:7px;height:7px;border-radius:50%%;background:#34C759;box-shadow:0 0 8px rgba(52,199,89,.5)}
  h1{margin:0 0 16px;font-size:21px;font-weight:600;letter-spacing:-.01em}
  .seg{display:flex;padding:3px;border-radius:11px;background:rgba(255,255,255,.05);border:1px solid rgba(255,255,255,.06);margin-bottom:18px}
  .seg button{flex:1;height:32px;border:none;border-radius:8px;background:transparent;color:#A1A1AA;font-size:12px;font-weight:500;cursor:pointer}
  .seg button.on{background:#F4F4F5;color:#09090B;font-weight:600}
  .qr-box{width:216px;height:216px;margin:0 auto 14px;padding:12px;border-radius:18px;background:#FFFFFF;display:flex;align-items:center;justify-content:center}
  .qr-box svg{width:100%%;height:100%%;display:block}
  .hint{font-size:12px;color:#A1A1AA;margin-bottom:16px;line-height:1.5}
  .meta{background:#0D0D10;border:1px solid rgba(255,255,255,.06);border-radius:14px;padding:12px 14px;display:flex;flex-direction:column;gap:8px;font-size:12px;margin-bottom:12px;text-align:left}
  .row{display:flex;justify-content:space-between;align-items:center;gap:8px}
  .lbl{color:#71717A;flex-shrink:0}
  .val{font-family:ui-monospace,SFMono-Regular,Consolas,monospace;color:#F4F4F5;font-weight:500;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
  .btns{display:grid;grid-template-columns:1fr 1fr;gap:8px}
  .btn{height:38px;border-radius:11px;border:1px solid rgba(255,255,255,.08);background:rgba(255,255,255,.05);color:#E4E4E7;font-size:12px;font-weight:500;cursor:pointer;text-decoration:none;display:inline-flex;align-items:center;justify-content:center}
  .btn.pri{background:#F4F4F5;border-color:#F4F4F5;color:#09090B;font-weight:600}
  .inp{width:100%%;height:36px;border-radius:10px;border:1px solid rgba(255,255,255,.12);background:#0A0A0D;color:#FAFAFA;padding:0 11px;font-size:12px;outline:none}
  .hidden{display:none!important}
</style>
</head>
<body>
  <div class="card">
    <div class="status"><i></i>就绪</div>
    <h1>%s</h1>
    <div class="seg">
      <button id="t-lan" class="on" onclick="sw('lan')">局域网直连</button>
      <button id="t-wan" onclick="sw('wan')">外网 5G (E2EE)</button>
    </div>

    <div id="p-lan">
      <div class="qr-box">%s</div>
      <div class="hint">同一 Wi-Fi 下手机扫码直连</div>
      <div class="meta">
        <div class="row"><span class="lbl">地址</span><span class="val">%s</span></div>
        <div class="row"><span class="lbl">配对码</span><span class="val" style="font-size:15px;letter-spacing:.1em;">%s</span></div>
      </div>
      <div class="btns">
        <button class="btn pri" onclick="navigator.clipboard.writeText('%s');this.textContent='已复制'">复制地址</button>
        <a class="btn" href="/RemoteDeck-CA.crt">安装证书</a>
      </div>
    </div>

    <div id="p-wan" class="hidden">
      <div id="wan-qr" class="qr-box"><span style="color:#71717A;font-size:12px;padding:12px;">填入中继域名后自动生成端到端加密二维码</span></div>
      <div id="wan-st" class="hint">零改动网卡 · AES-256-GCM 端到端加密（中继不可见）</div>
      <div style="display:flex;gap:6px;margin-bottom:10px;">
        <input id="relay-inp" class="inp" placeholder="https://你的中继域名 (如 *.workers.dev)" />
        <button class="btn pri" style="padding:0 14px;flex-shrink:0;height:36px;" onclick="saveRelay()">连接</button>
      </div>
      <button id="copy-wan" class="btn hidden" style="width:100%%;" onclick="copyWan()">复制外网加密专属链接</button>
    </div>
  </div>
  <script>
    let wanLink = '';
    function sw(m){
      document.getElementById('t-lan').classList.toggle('on', m==='lan');
      document.getElementById('t-wan').classList.toggle('on', m==='wan');
      document.getElementById('p-lan').classList.toggle('hidden', m!=='lan');
      document.getElementById('p-wan').classList.toggle('hidden', m!=='wan');
      if(m==='wan') refreshRelay();
    }
    async function refreshRelay(){
      const r = await fetch('/api/local/relay');
      if(!r.ok) return;
      const d = await r.json();
      if(d.relayUrl && !document.getElementById('relay-inp').value) document.getElementById('relay-inp').value = d.relayUrl;
      wanLink = d.shareLink || '';
      if(d.qrSvg) document.getElementById('wan-qr').innerHTML = d.qrSvg;
      document.getElementById('copy-wan').classList.toggle('hidden', !wanLink);
      if(d.relayUrl){
        document.getElementById('wan-st').textContent = d.connected ? '外网加密隧道已连通 · 手机 5G 扫码即连' : ('正在连接中继... ' + (d.lastErr||''));
      }
    }
    async function saveRelay(){
      const v = document.getElementById('relay-inp').value.trim();
      await fetch('/api/local/relay', {method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({relayUrl:v})});
      setTimeout(refreshRelay, 700);
    }
    function copyWan(){
      if(!wanLink) return;
      navigator.clipboard.writeText(wanLink);
      document.getElementById('copy-wan').textContent = '已复制（含本地 #key 端到端密钥）';
    }
    setInterval(()=>{ if(!document.getElementById('p-wan').classList.contains('hidden')) refreshRelay(); }, 2500);
  </script>
</body>
</html>`, g.hostname, g.hostname, lanQR, httpsURL, pinFmt, httpsURL)

	w.Header().Set("Content-Type", "text/html; charset=utf-8")
	w.Header().Set("Cache-Control", "no-store")
	_, _ = w.Write([]byte(page))
}

func (g *Gateway) handleInfo(w http.ResponseWriter, r *http.Request) {
	lanIP := g.primaryLanIP()
	disps, activeDisp := g.bridge.SnapshotDisplays()
	wins, activeWin := g.bridge.SnapshotWindows()
	g.mu.RLock()
	codec := g.lastCodec
	muted := g.hostMuted
	priv := g.privacyOn
	g.mu.RUnlock()

	writeJSON(w, http.StatusOK, map[string]any{
		"hostname":      g.hostname,
		"lanIp":         lanIP,
		"httpsUrl":      fmt.Sprintf("https://%s:%d", lanIP, g.httpsPort),
		"httpUrl":       fmt.Sprintf("http://%s:%d", lanIP, g.httpPort),
		"caCertUrl":     "/RemoteDeck-CA.crt",
		"authenticated": g.isAuthenticated(r),
		"codec":         codec,
		"hostMuted":     muted,
		"privacyOn":     priv,
		"displays":      disps,
		"activeDisplay": activeDisp,
		"windows":       wins,
		"activeWindow":  fmt.Sprintf("%d", activeWin),
		"termSessions":  g.terms.ListSessions(),
	})
}

func (g *Gateway) handleAuth(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	ip := clientIP(r)
	if g.limiter.IsLocked(ip) {
		writeJSON(w, http.StatusTooManyRequests, map[string]string{"error": "尝试次数过多，请 5 分钟后再试"})
		return
	}
	var req struct {
		Pin   string `json:"pin"`
		Trust bool   `json:"trust"`
	}
	if err := json.NewDecoder(http.MaxBytesReader(w, r.Body, 4096)).Decode(&req); err != nil {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "invalid request"})
		return
	}
	if subtle.ConstantTimeCompare([]byte(strings.TrimSpace(req.Pin)), []byte(g.pin)) != 1 {
		g.limiter.RecordFail(ip)
		writeJSON(w, http.StatusUnauthorized, map[string]string{"error": "PIN 码错误"})
		return
	}
	g.limiter.Clear(ip)
	ttl := 24 * time.Hour
	if req.Trust {
		ttl = 30 * 24 * time.Hour
	}
	g.issueTrustCookie(w, r, ttl)
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "trusted": req.Trust})
}

func (g *Gateway) handleWindows(w http.ResponseWriter, r *http.Request) {
	if !g.isAuthenticated(r) {
		http.Error(w, "unauthorized", http.StatusUnauthorized)
		return
	}
	g.bridge.SendWindowListReq()
	select {
	case <-g.bridge.winWaitCh:
	case <-time.After(350 * time.Millisecond):
	}
	wins, active := g.bridge.SnapshotWindows()
	writeJSON(w, http.StatusOK, map[string]any{"windows": wins, "activeWindow": fmt.Sprintf("%d", active)})
}

func (g *Gateway) handleDisplays(w http.ResponseWriter, r *http.Request) {
	if !g.isAuthenticated(r) {
		http.Error(w, "unauthorized", http.StatusUnauthorized)
		return
	}
	g.bridge.SendDisplayListReq()
	select {
	case <-g.bridge.dispWaitCh:
	case <-time.After(350 * time.Millisecond):
	}
	disps, active := g.bridge.SnapshotDisplays()
	writeJSON(w, http.StatusOK, map[string]any{"displays": disps, "activeDisplay": active})
}

func (g *Gateway) handleClipboard(w http.ResponseWriter, r *http.Request) {
	if !g.isAuthenticated(r) {
		http.Error(w, "unauthorized", http.StatusUnauthorized)
		return
	}
	if r.Method == http.MethodGet {
		g.bridge.SendClipGetReq()
		select {
		case txt := <-g.bridge.clipWaitCh:
			writeJSON(w, http.StatusOK, map[string]string{"text": txt})
		case <-time.After(450 * time.Millisecond):
			g.bridge.stateMu.RLock()
			txt := g.bridge.lastClipboard
			g.bridge.stateMu.RUnlock()
			writeJSON(w, http.StatusOK, map[string]string{"text": txt})
		}
		return
	}
	if r.Method == http.MethodPost {
		var req struct {
			Text string `json:"text"`
		}
		if err := json.NewDecoder(http.MaxBytesReader(w, r.Body, 70000)).Decode(&req); err != nil {
			http.Error(w, "bad body", http.StatusBadRequest)
			return
		}
		g.bridge.SendClipboardSet(req.Text)
		writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
		return
	}
	http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
}

func (g *Gateway) handleStreamWS(w http.ResponseWriter, r *http.Request) {
	if !g.isAuthenticated(r) {
		http.Error(w, "unauthorized", http.StatusUnauthorized)
		return
	}
	conn, err := g.upgrader.Upgrade(w, r, nil)
	if err != nil {
		return
	}
	conn.SetReadLimit(128 * 1024)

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

	defer func() {
		g.unregisterClient(c)
		c.Close()
	}()

	go func() {
		for {
			select {
			case <-c.done:
				return
			case msg := <-c.textCh:
				_ = conn.SetWriteDeadline(time.Now().Add(4 * time.Second))
				if err := conn.WriteMessage(websocket.TextMessage, msg); err != nil {
					c.Close()
					return
				}
			case cur := <-c.cursorCh:
				_ = conn.SetWriteDeadline(time.Now().Add(4 * time.Second))
				if err := conn.WriteMessage(websocket.BinaryMessage, cur); err != nil {
					c.Close()
					return
				}
			case aud := <-c.audioCh:
				_ = conn.SetWriteDeadline(time.Now().Add(4 * time.Second))
				if err := conn.WriteMessage(websocket.BinaryMessage, aud); err != nil {
					c.Close()
					return
				}
			case frame := <-c.videoCh:
				_ = conn.SetWriteDeadline(time.Now().Add(4 * time.Second))
				if err := conn.WriteMessage(websocket.BinaryMessage, frame); err != nil {
					c.Close()
					return
				}
			}
		}
	}()

	g.registerAndPrimeClient(c)

	for {
		mt, data, err := conn.ReadMessage()
		if err != nil {
			return
		}
		if mt == websocket.BinaryMessage {
			g.handleBinaryInput(data)
		} else if mt == websocket.TextMessage {
			g.handleJSONCommand(c, data)
		}
	}
}

func (g *Gateway) handleBinaryInput(b []byte) {
	if len(b) < 3 {
		return
	}
	switch b[0] {
	case 0x10:
		if len(b) >= 5 {
			x := int32(binary.LittleEndian.Uint16(b[1:3]))
			y := int32(binary.LittleEndian.Uint16(b[3:5]))
			g.bridge.SendInput(inputMouseAbs, false, x, y, 0)
		}
	case 0x11:
		if len(b) >= 5 {
			dx := int32(int16(binary.LittleEndian.Uint16(b[1:3])))
			dy := int32(int16(binary.LittleEndian.Uint16(b[3:5])))
			g.bridge.SendInput(inputMouseRel, false, dx, dy, 0)
		}
	case 0x12:
		g.bridge.SendInput(inputMouseBtn, b[2] != 0, 0, 0, uint32(b[1]))
	case 0x13:
		if len(b) >= 5 {
			dx := int32(int16(binary.LittleEndian.Uint16(b[1:3])))
			dy := int32(int16(binary.LittleEndian.Uint16(b[3:5])))
			g.bridge.SendInput(inputMouseWheel, false, dx, dy, 0)
		}
	case 0x14:
		if len(b) >= 4 {
			hid := uint32(binary.LittleEndian.Uint16(b[1:3]))
			g.bridge.SendInput(inputKeyHid, b[3] != 0, 0, 0, hid)
		}
	}
}

func (g *Gateway) handleJSONCommand(c *wsClient, raw []byte) {
	var cmd struct {
		Type       string   `json:"type"`
		Text       string   `json:"text"`
		Keys       []uint32 `json:"keys"`
		DisplayID  uint32   `json:"displayId"`
		WindowHwnd string   `json:"hwnd"`
		Width      uint16   `json:"width"`
		Height     uint16   `json:"height"`
		FPS        uint16   `json:"fps"`
		Bitrate    uint32   `json:"bitrate"`
		Enabled    bool     `json:"enabled"`
		Action     uint8    `json:"action"`
		// Alma Terminal fields
		TermID string `json:"termId"`
		Shell  string `json:"shell"`
		Data   string `json:"data"`
		Cols   int    `json:"cols"`
		Rows   int    `json:"rows"`
	}
	if err := json.Unmarshal(raw, &cmd); err != nil {
		return
	}
	switch cmd.Type {
	case "e2eeHello":
		// E2EE peer handshake -> push full initial state & fresh IDR immediately
		if c != nil {
			c.awaitingIDR.Store(true)
		}
		g.bridge.SendDisplayListReq()
		g.bridge.SendWindowListReq()
		g.bridge.SendForceKeyFrame()
	case "text":
		for _, r := range cmd.Text {
			if r > 0 && r <= 0x10FFFF {
				g.bridge.SendInput(inputTextUnicode, true, 0, 0, uint32(r))
			}
		}
	case "combo":
		for _, k := range cmd.Keys {
			g.bridge.SendInput(inputKeyHid, true, 0, 0, k)
		}
		for i := len(cmd.Keys) - 1; i >= 0; i-- {
			g.bridge.SendInput(inputKeyHid, false, 0, 0, cmd.Keys[i])
		}
	case "switchDisplay":
		g.bridge.SendSwitchDisplay(cmd.DisplayID)
		g.bridge.SendForceKeyFrame()
	case "switchWindow":
		hwnd, _ := strconv.ParseUint(cmd.WindowHwnd, 10, 64)
		g.bridge.SendSwitchWindow(hwnd)
	case "getWindows":
		g.bridge.SendWindowListReq()
	case "getDisplays":
		g.bridge.SendDisplayListReq()
	case "reconfigure":
		if cmd.FPS == 0 {
			cmd.FPS = 60
		}
		if cmd.Bitrate == 0 {
			cmd.Bitrate = 28000
		}
		g.bridge.SendReconfigure(0, cmd.Width, cmd.Height, cmd.FPS, cmd.Bitrate)
		g.bridge.SendForceKeyFrame()
	case "forceIdr":
		if c != nil {
			c.awaitingIDR.Store(true)
		}
		g.bridge.SendForceKeyFrame()
	case "clientVideo":
		if c != nil {
			c.videoOn.Store(cmd.Enabled)
			if cmd.Enabled {
				c.awaitingIDR.Store(true)
				g.bridge.SendForceKeyFrame()
			}
		}
	case "clientAudio":
		if c != nil {
			c.audioOn.Store(cmd.Enabled)
		}
	case "privacy":
		g.mu.Lock()
		g.privacyOn = cmd.Enabled
		g.mu.Unlock()
		g.bridge.SendPrivacy(cmd.Enabled, false)
	case "hostMute":
		g.mu.Lock()
		g.hostMuted = cmd.Enabled
		g.mu.Unlock()
		g.bridge.SendHostMute(cmd.Enabled)
	case "power":
		g.bridge.SendPower(cmd.Action)
	case "ctrlAltDel":
		g.bridge.SendCtrlAltDel()
	case "clipGet":
		g.bridge.SendClipGetReq()
	case "clipSet":
		g.bridge.SendClipboardSet(cmd.Text)

	// ==================== Alma / herdr Native Mobile Console Commands ====================
	case "termOpen":
		info, sb, err := g.terms.EnsureDefaultSession(cmd.Cols, cmd.Rows)
		if err != nil {
			g.sendClientJSON(c, map[string]any{"type": "termErr", "error": err.Error()})
			return
		}
		g.sendClientJSON(c, map[string]any{
			"type":       "termInit",
			"sessions":   g.terms.ListSessions(),
			"activeId":   info.ID,
			"session":    info,
			"scrollback": sb,
		})
	case "termNew":
		info, err := g.terms.CreateSession(cmd.Shell, "", cmd.Cols, cmd.Rows)
		if err != nil {
			g.sendClientJSON(c, map[string]any{"type": "termErr", "error": err.Error()})
			return
		}
		_, sb, _ := g.terms.GetScrollback(info.ID)
		g.broadcastJSON(map[string]any{
			"type":       "termInit",
			"sessions":   g.terms.ListSessions(),
			"activeId":   info.ID,
			"session":    info,
			"scrollback": sb,
		})
	case "termSwitch":
		info, sb, ok := g.terms.GetScrollback(cmd.TermID)
		if !ok {
			return
		}
		g.sendClientJSON(c, map[string]any{
			"type":       "termInit",
			"sessions":   g.terms.ListSessions(),
			"activeId":   info.ID,
			"session":    info,
			"scrollback": sb,
		})
	case "termIn":
		_ = g.terms.WriteInput(cmd.TermID, cmd.Data)
	case "termResize":
		g.terms.Resize(cmd.TermID, cmd.Cols, cmd.Rows)
	case "termClose":
		g.terms.CloseSession(cmd.TermID)
		list := g.terms.ListSessions()
		if len(list) == 0 {
			info, sb, err := g.terms.EnsureDefaultSession(cmd.Cols, cmd.Rows)
			if err == nil {
				g.broadcastJSON(map[string]any{
					"type": "termInit", "sessions": g.terms.ListSessions(),
					"activeId": info.ID, "session": info, "scrollback": sb,
				})
			}
		} else {
			info, sb, _ := g.terms.GetScrollback(list[0].ID)
			g.broadcastJSON(map[string]any{
				"type": "termInit", "sessions": list,
				"activeId": info.ID, "session": info, "scrollback": sb,
			})
		}
	}
}

// ==================== Hidden Loopback RemoteHost Supervisor ====================

func startHiddenHostSupervisor(exeDir string, port int, ipcKey string) func() {
	hostExe := filepath.Join(exeDir, "RemoteHost.exe")
	var mu sync.Mutex
	var activeCmd *exec.Cmd
	stopped := false

	go func() {
		for {
			mu.Lock()
			if stopped {
				mu.Unlock()
				return
			}
			cmd := exec.Command(hostExe,
				"--bind-ip", "127.0.0.1",
				"--lan-port", strconv.Itoa(port),
				"--no-beacon",
				"--access-code", ipcKey,
				"--fps", "60",
				"--bitrate", "28000",
			)
			cmd.Dir = exeDir
			hideProcessWindow(cmd)
			if err := cmd.Start(); err != nil {
				mu.Unlock()
				log.Printf("[HostSupervisor] Failed to launch RemoteHost.exe: %v", err)
				time.Sleep(2 * time.Second)
				continue
			}
			activeCmd = cmd
			mu.Unlock()

			_ = cmd.Wait()
			mu.Lock()
			activeCmd = nil
			isStopped := stopped
			mu.Unlock()
			if isStopped {
				return
			}
			time.Sleep(1 * time.Second)
		}
	}()

	return func() {
		mu.Lock()
		stopped = true
		cmd := activeCmd
		mu.Unlock()
		if cmd != nil && cmd.Process != nil {
			_ = cmd.Process.Kill()
		}
	}
}

func openLocalPairWindow(pairURL string) {
	if runtime.GOOS != "windows" {
		return
	}
	candidates := []string{
		`C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe`,
		`C:\Program Files\Microsoft\Edge\Application\msedge.exe`,
	}
	for _, bin := range candidates {
		if _, err := os.Stat(bin); err == nil {
			_ = exec.Command(bin, "--app="+pairURL, "--window-size=430,630").Start()
			return
		}
	}
	_ = exec.Command("rundll32", "url.dll,FileProtocolHandler", pairURL).Start()
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(v)
}

func main() {
	hostIP := flag.String("host-ip", "127.0.0.1", "RemoteHost UDP IP")
	hostPort := flag.Int("host-port", 48900, "RemoteHost UDP port")
	accessKey := flag.String("access-key", "", "SipHash access key matching RemoteHost")
	spawnHost := flag.Bool("spawn-host", false, "Automatically launch & supervise hidden RemoteHost.exe on 127.0.0.1 with random key")
	openQR := flag.Bool("open-qr", false, "Pop up compact scan-to-connect QR window on start")
	httpPort := flag.Int("http-port", 48980, "Local HTTP port")
	httpsPort := flag.Int("https-port", 48943, "LAN HTTPS/WSS port (enables WebCodecs hardware decoding)")
	pinFlag := flag.String("pin", os.Getenv("REMOTEDECK_PIN"), "6-digit pairing PIN (auto-generated if empty)")
	e2eeRelay := flag.String("e2ee-relay", os.Getenv("REMOTEDECK_E2EE_RELAY"), "Optional outbound 443 Alma-style E2EE relay URL")
	flag.Parse()

	exePath, _ := os.Executable()
	exeDir := filepath.Dir(exePath)
	certDir := filepath.Join(exeDir, "gateway_certs")

	pin := strings.TrimSpace(*pinFlag)
	if len(pin) < 4 {
		pin = loadOrCreateSecretFile(filepath.Join(certDir, "pin.txt"), randomSixDigitPIN)
	}
	cookieKey := []byte(loadOrCreateSecretFile(filepath.Join(certDir, "cookie.key"), func() string { return randomSecretHex(32) }))

	e2eeCfg, err := loadOrInitE2EEConfig(certDir)
	if err != nil {
		log.Fatalf("E2EE key init failed: %v", err)
	}

	ipcKey := strings.TrimSpace(*accessKey)
	var stopSupervisor func()
	if *spawnHost {
		ipcKey = randomSecretHex(32)
		*hostIP = "127.0.0.1"
		stopSupervisor = startHiddenHostSupervisor(exeDir, *hostPort, ipcKey)
		defer stopSupervisor()
	} else if ipcKey == "" {
		ipcKey = defaultLanAccessKey
	}

	bridge, err := NewHostBridge(*hostIP, *hostPort, ipcKey)
	if err != nil {
		log.Fatalf("HostBridge init failed: %v", err)
	}
	if err := bridge.Start(); err != nil {
		log.Fatalf("HostBridge start failed: %v", err)
	}
	defer bridge.Stop()

	cert, caPEM, err := loadOrGenerateGatewayTLS(certDir)
	if err != nil {
		log.Fatalf("TLS cert generation failed: %v", err)
	}

	gw := NewGateway(bridge, exeDir, pin, cookieKey, caPEM, *httpsPort, *httpPort)
	defer gw.terms.CloseAll()
	gw.e2eeCfg = e2eeCfg
	gw.e2eeSup = NewE2EERelaySupervisor(gw, e2eeCfg, certDir, *e2eeRelay)

	lanIP := gw.primaryLanIP()
	pairURL := fmt.Sprintf("http://127.0.0.1:%d/pair", *httpPort)
	fmt.Println("============================================================")
	fmt.Println("  RemoteDeck  (4K 远程桌面 + Alma 原生终端 + 端到端加密中继)")
	fmt.Printf("  电脑扫码卡片 : %s\n", pairURL)
	fmt.Printf("  局域网直连   : https://%s:%d\n", lanIP, *httpsPort)
	fmt.Printf("  固定 6 位 PIN: %s\n", pin)
	fmt.Println("============================================================")

	go func() {
		httpSrv := &http.Server{
			Addr:              fmt.Sprintf("127.0.0.1:%d", *httpPort),
			Handler:           gw.Routes(),
			ReadHeaderTimeout: 5 * time.Second,
		}
		if err := httpSrv.ListenAndServe(); err != nil && err != http.ErrServerClosed {
			log.Printf("[HTTP] stopped: %v", err)
		}
	}()

	if *openQR {
		go func() {
			time.Sleep(450 * time.Millisecond)
			openLocalPairWindow(pairURL)
		}()
	}

	httpsSrv := &http.Server{
		Addr:    fmt.Sprintf(":%d", *httpsPort),
		Handler: gw.Routes(),
		TLSConfig: &tls.Config{
			MinVersion:   tls.VersionTLS12,
			Certificates: []tls.Certificate{cert},
		},
		ReadHeaderTimeout: 5 * time.Second,
	}

	sigCh := make(chan os.Signal, 1)
	signal.Notify(sigCh, os.Interrupt, syscall.SIGTERM)
	go func() {
		<-sigCh
		_ = httpsSrv.Close()
	}()

	if err := httpsSrv.ListenAndServeTLS("", ""); err != nil && err != http.ErrServerClosed {
		log.Fatalf("[HTTPS] failed: %v", err)
	}
}
