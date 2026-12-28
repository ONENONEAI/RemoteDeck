package main

import (
	"bytes"
	"crypto/x509"
	"encoding/pem"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"unicode/utf8"
)

func TestTruncateUTF8SafeAndQRReedSolomon(t *testing.T) {
	// Verify RS syndrome == 0 across single-block (V4) and 2-block interleaved (V7/V8 E2EE link) specs!
	e2eeSample := "https://remotedeck-e2ee-relay.example.workers.dev/?room=0123456789abcdef0123456789abcdef#key=ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmno01"
	for _, spec := range qrSpecs {
		capLen := spec.totalDataBytes() - 2
		sample := e2eeSample
		if len(sample) > capLen {
			sample = sample[:capLen]
		}
		dataCW := encodeQRData([]byte(sample), spec.totalDataBytes())
		for b := 0; b < spec.numBlocks; b++ {
			blk := dataCW[b*spec.dataPerBlk : (b+1)*spec.dataPerBlk]
			ec := rsEncode(blk, spec.ecPerBlk)
			cw := append(append([]byte(nil), blk...), ec...)
			var root byte = 1
			for r := 0; r < spec.ecPerBlk; r++ {
				var syn byte
				for _, v := range cw {
					syn = gfMul(syn, root) ^ v
				}
				if syn != 0 {
					t.Fatalf("V%d block %d RS syndrome non-zero at root 2^%d: 0x%02x", spec.version, b, r, syn)
				}
				root = gfMul(root, 2)
			}
		}
	}
	// Verify ISO/IEC 18004 Annex D Golay(18,6) version info constants
	if got := qrVersionBits(7); got != 0x07C94 {
		t.Fatalf("expected V7 version bits 0x07C94, got 0x%05X", got)
	}
	if got := qrVersionBits(8); got != 0x085BC {
		t.Fatalf("expected V8 version bits 0x085BC, got 0x%05X", got)
	}
	if svg := RenderQRSVG(e2eeSample); !strings.Contains(svg, "<svg") {
		t.Fatalf("expected valid QR SVG for 136-byte E2EE link")
	}

	src := strings.Repeat("远程桌面极速操控👍😂", 120)
	for limit := 1; limit <= 200; limit++ {
		cut := truncateUTF8Safe([]byte(src), limit)
		if len(cut) > limit {
			t.Fatalf("exceeded limit %d: got %d", limit, len(cut))
		}
		if !utf8.Valid(cut) {
			t.Fatalf("invalid UTF-8 produced at limit=%d", limit)
		}
	}
}

func TestRenderQRSVGAndGatewaySecurity(t *testing.T) {
	certDir := t.TempDir()
	_, caPEM, err := loadOrGenerateGatewayTLS(certDir)
	if err != nil {
		t.Fatalf("loadOrGenerateGatewayTLS failed: %v", err)
	}
	blk, _ := pem.Decode(caPEM)
	if blk == nil {
		t.Fatalf("expected valid CA PEM")
	}
	caCert, err := x509.ParseCertificate(blk.Bytes)
	if err != nil || !caCert.IsCA {
		t.Fatalf("expected valid Root CA cert, err=%v isCA=%v", err, caCert != nil && caCert.IsCA)
	}

	bridge, err := NewHostBridge("127.0.0.1", 48999, "test-random-key")
	if err != nil {
		t.Fatalf("NewHostBridge failed: %v", err)
	}
	gw := NewGateway(bridge, certDir, "130527", []byte("0123456789abcdef0123456789abcdef"), caPEM, 48943, 48980)
	defer gw.terms.CloseAll()
	mux := gw.Routes()

	// 1. /pair MUST reject non-loopback LAN callers with 403
	lanReq := httptest.NewRequest(http.MethodGet, "http://10.30.20.95:48980/pair", nil)
	lanReq.RemoteAddr = "10.30.20.188:54321"
	lanRec := httptest.NewRecorder()
	mux.ServeHTTP(lanRec, lanReq)
	if lanRec.Code != http.StatusForbidden {
		t.Fatalf("expected 403 for non-loopback /pair, got %d", lanRec.Code)
	}

	// 2. /pair from 127.0.0.1 MUST succeed and render valid QR SVG
	loReq := httptest.NewRequest(http.MethodGet, "http://127.0.0.1:48980/pair", nil)
	loReq.RemoteAddr = "127.0.0.1:54321"
	loRec := httptest.NewRecorder()
	mux.ServeHTTP(loRec, loReq)
	if loRec.Code != http.StatusOK || !strings.Contains(loRec.Body.String(), "<svg") {
		t.Fatalf("expected 200 with QR SVG on loopback /pair, got code=%d", loRec.Code)
	}

	// 3. QR scan-to-pair URL (?pair=<token>) issues 30-day rd_trust cookie and 302 redirects cleanly to /
	pairReq := httptest.NewRequest(http.MethodGet, "https://10.30.20.95:48943/?pair="+gw.pairToken, nil)
	pairRec := httptest.NewRecorder()
	mux.ServeHTTP(pairRec, pairReq)
	if pairRec.Code != http.StatusFound || pairRec.Header().Get("Location") != "/" {
		t.Fatalf("expected 302 redirect to /, got %d loc=%s", pairRec.Code, pairRec.Header().Get("Location"))
	}
	cookies := pairRec.Result().Cookies()
	if len(cookies) == 0 || cookies[0].Name != "rd_trust" {
		t.Fatalf("expected rd_trust cookie from QR pair")
	}

	// 4. Plaintext ?pin= query parameter MUST NOT authenticate anymore!
	pinLeakReq := httptest.NewRequest(http.MethodGet, "https://10.30.20.95:48943/api/windows?pin=130527", nil)
	pinLeakRec := httptest.NewRecorder()
	mux.ServeHTTP(pinLeakRec, pinLeakReq)
	if pinLeakRec.Code != http.StatusUnauthorized {
		t.Fatalf("SECURITY FAILURE: plaintext ?pin= query was accepted (%d)!", pinLeakRec.Code)
	}

	// 5. CSWSH CheckOrigin MUST reject cross-origin attacker page and accept same-host
	evilWS := httptest.NewRequest(http.MethodGet, "https://10.30.20.95:48943/ws/stream", nil)
	evilWS.Host = "10.30.20.95:48943"
	evilWS.Header.Set("Origin", "https://evil.example.com")
	if gw.upgrader.CheckOrigin(evilWS) {
		t.Fatalf("SECURITY FAILURE: cross-origin WebSocket was allowed!")
	}
	goodWS := httptest.NewRequest(http.MethodGet, "https://10.30.20.95:48943/ws/stream", nil)
	goodWS.Host = "10.30.20.95:48943"
	goodWS.Header.Set("Origin", "https://10.30.20.95:48943")
	if !gw.upgrader.CheckOrigin(goodWS) {
		t.Fatalf("same-origin WebSocket was unexpectedly rejected")
	}
}

func TestE2EECipherRoundtripAndSecurity(t *testing.T) {
	cfg, err := loadOrInitE2EEConfig(t.TempDir())
	if err != nil {
		t.Fatalf("loadOrInitE2EEConfig failed: %v", err)
	}
	hostCipher, err := newE2EECipher(cfg.KeyRaw, e2eeDirHostToPeer, e2eeDirPeerToHost)
	if err != nil {
		t.Fatalf("hostCipher init failed: %v", err)
	}
	peerCipher, err := newE2EECipher(cfg.KeyRaw, e2eeDirPeerToHost, e2eeDirHostToPeer)
	if err != nil {
		t.Fatalf("peerCipher init failed: %v", err)
	}

	// 1. Host -> Peer roundtrip
	sampleVideo := []byte{0x01, 0x01, 1, 2, 3, 4, 5, 6, 7, 8, 0x00, 0x00, 0x00, 0x01, 0x67}
	wire := hostCipher.SealFrame(e2eeInnerBinaryRaw, sampleVideo)
	if wire[0] != 0xEE {
		t.Fatalf("expected 0xEE magic prefix")
	}
	typ, plain, err := peerCipher.OpenFrame(wire)
	if err != nil || typ != e2eeInnerBinaryRaw || !bytes.Equal(plain, sampleVideo) {
		t.Fatalf("peer OpenFrame mismatch: typ=%d err=%v", typ, err)
	}

	// 2. Reflection attack MUST fail (Host must reject its own 0x01 frame reflected back by malicious relay!)
	if _, _, err := hostCipher.OpenFrame(wire); err == nil {
		t.Fatalf("SECURITY FAILURE: direction reflection attack was not blocked!")
	}

	// 3. Ciphertext tampering MUST fail AES-256-GCM authentication
	tampered := append([]byte(nil), wire...)
	tampered[len(tampered)-3] ^= 0xFF
	if _, _, err := peerCipher.OpenFrame(tampered); err == nil {
		t.Fatalf("SECURITY FAILURE: tampered GCM ciphertext was accepted!")
	}

	// 4. Old packet replay MUST fail once sequence advances beyond window
	firstPeerPkt := peerCipher.SealFrame(e2eeInnerTextJSON, []byte(`{"type":"e2eeHello"}`))
	// Advance sequence by 80 packets
	for i := 0; i < 80; i++ {
		pkt := peerCipher.SealFrame(e2eeInnerTextJSON, []byte(`{"type":"forceIdr"}`))
		if _, _, err := hostCipher.OpenFrame(pkt); err != nil {
			t.Fatalf("valid packet %d rejected: %v", i, err)
		}
	}
	// Now try replaying sequence #2 (we create an old seq #2 by testing a pre-sealed seq #2)
	secondPeerCipher, _ := newE2EECipher(cfg.KeyRaw, e2eeDirPeerToHost, e2eeDirHostToPeer)
	_ = secondPeerCipher.SealFrame(e2eeInnerTextJSON, []byte(`{}`)) // seq 1
	oldSeq2 := secondPeerCipher.SealFrame(e2eeInnerTextJSON, []byte(`{"type":"power","action":2}`))
	if _, _, err := hostCipher.OpenFrame(oldSeq2); err == nil {
		t.Fatalf("SECURITY FAILURE: replayed old seq=2 packet was accepted after seq=80!")
	}
	// Fresh browser reconnect (seq == 1) MUST succeed cleanly
	if _, _, err := hostCipher.OpenFrame(firstPeerPkt); err != nil {
		t.Fatalf("expected fresh reconnect seq=1 to reset window cleanly, got: %v", err)
	}
}

func TestAlmaTerminalTriage(t *testing.T) {
	st, snip, acts := detectAlmaTriage("Applying database migration...\nDo you want to proceed? (Y/n)")
	if st != "waiting_approval" || len(acts) == 0 || acts[0].Send != "y\r" {
		t.Fatalf("expected Y/n approval triage, got status=%s snip=%s acts=%+v", st, snip, acts)
	}

	st2, _, acts2 := detectAlmaTriage("Select an option:\n❯ 1. Production\n  2. Staging")
	if st2 != "waiting_approval" || len(acts2) < 3 || acts2[0].Send != "1\r" {
		t.Fatalf("expected numbered option triage, got status=%s acts=%+v", st2, acts2)
	}

	st3, _, acts3 := detectAlmaTriage("Build succeeded in 4.2s\nPS C:\\Projects\\RemoteDeck> ")
	if st3 != "idle" || len(acts3) != 0 {
		t.Fatalf("expected PowerShell idle prompt detection, got status=%s acts=%+v", st3, acts3)
	}
}
