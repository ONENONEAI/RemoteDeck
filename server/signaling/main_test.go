package main

import (
	"bytes"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"

	"github.com/gorilla/websocket"
)

func TestGenerateTurnCredentials(t *testing.T) {
	user, cred := GenerateTurnCredentials("802194531", "supersecret", 3600, 1700000000)
	if user != "1700003600:802194531" {
		t.Fatalf("unexpected username: %s", user)
	}
	if len(cred) < 20 {
		t.Fatalf("unexpected base64 credential length: %s", cred)
	}
}

func TestJWTMintAndVerify(t *testing.T) {
	tok, err := mintJWT("usr_1234", "secret_key", time.Hour)
	if err != nil {
		t.Fatalf("mintJWT failed: %v", err)
	}
	sub, err := verifyJWT(tok, "secret_key")
	if err != nil || sub != "usr_1234" {
		t.Fatalf("verifyJWT failed: sub=%s err=%v", sub, err)
	}
	if _, err := verifyJWT(tok, "wrong_secret"); err == nil {
		t.Fatalf("expected invalid signature error")
	}
}

func TestEndToEndSignalingAndWOL(t *testing.T) {
	store := NewStore("")
	srv := NewServer("rtc.test.local", "turn-secret", "jwt-secret", store)
	ts := httptest.NewServer(srv.Routes())
	defer ts.Close()

	// 1. Register user
	regResp := postJSON(t, ts.URL+"/api/v1/auth/register", "", map[string]string{
		"account":  "alice",
		"password": "password123",
	})
	token := regResp["access_token"].(string)

	// 2. Register Host & Controller devices on same LAN subnet
	hostDev := postJSON(t, ts.URL+"/api/v1/devices/register", token, map[string]any{
		"alias":      "Gaming-PC-5090",
		"os_version": "Windows 11",
		"mac_addr":   "AA:BB:CC:DD:EE:01",
		"lan_subnet": "192.168.1.0/24",
	})
	helperDev := postJSON(t, ts.URL+"/api/v1/devices/register", token, map[string]any{
		"alias":      "Office-MiniPC",
		"os_version": "Windows 11",
		"mac_addr":   "AA:BB:CC:DD:EE:02",
		"lan_subnet": "192.168.1.0/24",
	})

	hostID := hostDev["device_id"].(string)
	hostSecret := hostDev["device_secret"].(string)
	helperID := helperDev["device_id"].(string)
	helperSecret := helperDev["device_secret"].(string)

	// 3. Connect helper & host via WebSocket
	wsBase := "ws" + strings.TrimPrefix(ts.URL, "http")
	hostWS, _, err := websocket.DefaultDialer.Dial(wsBase+"/ws/v1?device_id="+hostID+"&device_secret="+hostSecret, nil)
	if err != nil {
		t.Fatalf("host ws dial failed: %v", err)
	}
	defer hostWS.Close()

	helperWS, _, err := websocket.DefaultDialer.Dial(wsBase+"/ws/v1?device_id="+helperID+"&device_secret="+helperSecret, nil)
	if err != nil {
		t.Fatalf("helper ws dial failed: %v", err)
	}
	defer helperWS.Close()

	// 4. Send session.invite from helper -> host and verify FromDevice anti-spoofing
	invite := Envelope{
		Type:       "session.invite",
		SessionID:  "sess_001",
		FromDevice: "spoofed_id",
		ToDevice:   hostID,
		Payload:    json.RawMessage(`{"auth_mode":"account"}`),
	}
	if err := helperWS.WriteJSON(invite); err != nil {
		t.Fatalf("write invite failed: %v", err)
	}
	var got Envelope
	if err := hostWS.ReadJSON(&got); err != nil {
		t.Fatalf("host read invite failed: %v", err)
	}
	if got.Type != "session.invite" || got.FromDevice != helperID {
		t.Fatalf("unexpected forwarded invite: %+v", got)
	}

	// 5. Disconnect host, then trigger WOL and verify helper receives device.wol_dispatch
	_ = hostWS.Close()
	time.Sleep(50 * time.Millisecond)

	wolResp := postJSON(t, ts.URL+"/api/v1/devices/"+hostID+"/wol", token, map[string]any{})
	if wolResp["status"] != "dispatched" || wolResp["helper_device_id"] != helperID {
		t.Fatalf("unexpected wol response: %+v", wolResp)
	}
	var wolMsg Envelope
	if err := helperWS.ReadJSON(&wolMsg); err != nil {
		t.Fatalf("helper read wol failed: %v", err)
	}
	if wolMsg.Type != "device.wol_dispatch" {
		t.Fatalf("expected device.wol_dispatch, got %s", wolMsg.Type)
	}

	// 6. Security regression test: unowned device CANNOT be hijacked over WebSocket by Alice's JWT
	unownedDev := postJSON(t, ts.URL+"/api/v1/devices/register", "", map[string]any{
		"alias":      "Standalone-Host",
		"os_version": "Windows 11",
	})
	unownedID := unownedDev["device_id"].(string)
	unownedSecret := unownedDev["device_secret"].(string)

	hijackHdr := http.Header{}
	hijackHdr.Set("Authorization", "Bearer "+token)
	hijackHdr.Set("X-Device-ID", unownedID)
	if badWS, _, err := websocket.DefaultDialer.Dial(wsBase+"/ws/v1", hijackHdr); err == nil {
		_ = badWS.Close()
		t.Fatalf("SECURITY FAILURE: unowned device was hijacked using unrelated user JWT!")
	}

	// 7. Header-based X-Device-ID + X-Device-Secret auth succeeds without exposing secrets in URL
	goodHdr := http.Header{}
	goodHdr.Set("X-Device-ID", unownedID)
	goodHdr.Set("X-Device-Secret", unownedSecret)
	goodWS, _, err := websocket.DefaultDialer.Dial(wsBase+"/ws/v1", goodHdr)
	if err != nil {
		t.Fatalf("header-authenticated ws dial failed: %v", err)
	}
	defer goodWS.Close()

	// 8. Cross-account signaling isolation: unowned attacker device CANNOT send signaling to Alice's device
	_ = goodWS.WriteJSON(Envelope{
		Type:      "session.invite",
		SessionID: "evil_sess",
		ToDevice:  helperID,
	})
	var rej Envelope
	if err := goodWS.ReadJSON(&rej); err != nil || rej.Type != "session.reject" {
		t.Fatalf("expected 403 session.reject for cross-account signaling, got %+v (err=%v)", rej, err)
	}
}

func TestWssBinaryRelay443(t *testing.T) {
	store := NewStore("")
	srv := NewServer("rtc.test.local", "turn-secret", "jwt-secret", store)
	ts := httptest.NewServer(srv.Routes())
	defer ts.Close()

	reg := postJSON(t, ts.URL+"/api/v1/auth/register", "", map[string]string{
		"account": "bob", "password": "password123",
	})
	tok := reg["access_token"].(string)
	dev := postJSON(t, ts.URL+"/api/v1/devices/register", tok, map[string]any{
		"alias": "C28", "os_version": "Windows 11",
	})
	devID := dev["device_id"].(string)
	devSecret := dev["device_secret"].(string)
	wsBase := "ws" + strings.TrimPrefix(ts.URL, "http")

	// Unauthorized client must be rejected
	if bad, _, err := websocket.DefaultDialer.Dial(wsBase+"/ws/relay?device_id="+devID+"&role=client", nil); err == nil {
		_ = bad.Close()
		t.Fatalf("expected unauthorized relay client rejection")
	}

	// Host joins with device_secret, Client joins with owner JWT
	hostHdr := http.Header{"X-Device-ID": {devID}, "X-Device-Secret": {devSecret}}
	hostConn, _, err := websocket.DefaultDialer.Dial(wsBase+"/ws/relay?role=host", hostHdr)
	if err != nil {
		t.Fatalf("host relay dial failed: %v", err)
	}
	defer hostConn.Close()

	clientHdr := http.Header{"Authorization": {"Bearer " + tok}, "X-Device-ID": {devID}}
	clientConn, _, err := websocket.DefaultDialer.Dial(wsBase+"/ws/relay?role=client", clientHdr)
	if err != nil {
		t.Fatalf("client relay dial failed: %v", err)
	}
	defer clientConn.Close()

	// Verify Host -> Client binary video frame relay
	fakeFrame := []byte{0x01, 0x01, 0, 0, 0, 0, 0, 0, 0, 1, 0x00, 0x00, 0x00, 0x01, 0x67}
	if err := hostConn.WriteMessage(websocket.BinaryMessage, fakeFrame); err != nil {
		t.Fatalf("host write binary failed: %v", err)
	}
	mt, got, err := clientConn.ReadMessage()
	if err != nil || mt != websocket.BinaryMessage || !bytes.Equal(got, fakeFrame) {
		t.Fatalf("client relay recv mismatch: mt=%d got=%x err=%v", mt, got, err)
	}

	// Verify Client -> Host binary mouse input relay
	mousePkt := []byte{0x11, 0x0A, 0x00, 0xF6, 0xFF}
	if err := clientConn.WriteMessage(websocket.BinaryMessage, mousePkt); err != nil {
		t.Fatalf("client write input failed: %v", err)
	}
	mt, gotIn, err := hostConn.ReadMessage()
	if err != nil || mt != websocket.BinaryMessage || !bytes.Equal(gotIn, mousePkt) {
		t.Fatalf("host relay input recv mismatch: mt=%d got=%x err=%v", mt, gotIn, err)
	}
}

func TestZeroKnowledgeE2EERelay(t *testing.T) {
	store := NewStore("")
	srv := NewServer("rtc.test.local", "turn-secret", "jwt-secret", store)
	ts := httptest.NewServer(srv.Routes())
	defer ts.Close()

	wsBase := "ws" + strings.TrimPrefix(ts.URL, "http")
	roomHash := "0123456789abcdef0123456789abcdef"

	hostConn, _, err := websocket.DefaultDialer.Dial(wsBase+"/ws/e2ee?room="+roomHash+"&role=host", nil)
	if err != nil {
		t.Fatalf("e2ee host dial failed: %v", err)
	}
	defer hostConn.Close()

	clientConn, _, err := websocket.DefaultDialer.Dial(wsBase+"/ws/e2ee?room="+roomHash+"&role=client", nil)
	if err != nil {
		t.Fatalf("e2ee client dial failed: %v", err)
	}

	// Non-0xEE plaintext binary frame MUST be dropped by zero-knowledge relay
	_ = clientConn.WriteMessage(websocket.BinaryMessage, bytes.Repeat([]byte{0x01}, 40))

	// Valid 0xEE opaque ciphertext frame (>= 30 bytes) MUST be forwarded intact
	opaque := append([]byte{0xEE, 0x02}, bytes.Repeat([]byte{0xA5}, 36)...)
	if err := clientConn.WriteMessage(websocket.BinaryMessage, opaque); err != nil {
		t.Fatalf("e2ee client write failed: %v", err)
	}
	mt, got, err := hostConn.ReadMessage()
	if err != nil || mt != websocket.BinaryMessage || !bytes.Equal(got, opaque) {
		t.Fatalf("e2ee host recv mismatch: mt=%d got=%x err=%v", mt, got, err)
	}

	// Closing the last client MUST send {"relay":"peer_left"} so host sleeps 4K video upload!
	_ = clientConn.Close()
	_ = hostConn.SetReadDeadline(time.Now().Add(2 * time.Second))
	mt2, ctrlMsg, err := hostConn.ReadMessage()
	if err != nil || mt2 != websocket.TextMessage || !strings.Contains(string(ctrlMsg), "peer_left") {
		t.Fatalf("expected peer_left notification on client disconnect, got mt=%d msg=%s err=%v", mt2, string(ctrlMsg), err)
	}
}

func postJSON(t *testing.T, url, bearer string, body any) map[string]any {
	t.Helper()
	raw, _ := json.Marshal(body)
	req, _ := http.NewRequest(http.MethodPost, url, bytes.NewReader(raw))
	req.Header.Set("Content-Type", "application/json")
	if bearer != "" {
		req.Header.Set("Authorization", "Bearer "+bearer)
	}
	resp, err := http.DefaultClient.Do(req)
	if err != nil {
		t.Fatalf("POST %s failed: %v", url, err)
	}
	defer resp.Body.Close()
	var out map[string]any
	_ = json.NewDecoder(resp.Body).Decode(&out)
	return out
}
