package main

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/tls"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/pem"
	"math/big"
	"net"
	"os"
	"path/filepath"
	"strings"
	"time"
)

func isVirtualOrProxyInterface(name string) bool {
	n := strings.ToLower(name)
	for _, kw := range []string{"clash", "mihomo", "sing-box", "tun", "tap", "vpn", "wireguard", "wintun", "vethernet", "wsl", "docker", "vmware", "virtualbox", "hyper-v", "loopback", "utun"} {
		if strings.Contains(n, kw) {
			return true
		}
	}
	return false
}

func isPrivateLanIPv4(ip net.IP) bool {
	v4 := ip.To4()
	if v4 == nil {
		return false
	}
	// Exclude RFC 2544 / Clash Fake-IP 198.18.0.0/15 and link-local 169.254.0.0/16
	if v4[0] == 198 && (v4[1] == 18 || v4[1] == 19) {
		return false
	}
	if v4[0] == 169 && v4[1] == 254 {
		return false
	}
	return v4[0] == 192 && v4[1] == 168 ||
		v4[0] == 10 ||
		(v4[0] == 172 && v4[1] >= 16 && v4[1] <= 31)
}

func detectPhysicalLanIPs() []net.IP {
	var preferred []net.IP
	var fallback []net.IP
	ifaces, err := net.Interfaces()
	if err != nil {
		return nil
	}
	for _, iface := range ifaces {
		if (iface.Flags&net.FlagUp) == 0 || (iface.Flags&net.FlagLoopback) != 0 {
			continue
		}
		if isVirtualOrProxyInterface(iface.Name) {
			continue
		}
		addrs, err := iface.Addrs()
		if err != nil {
			continue
		}
		for _, a := range addrs {
			if ipnet, ok := a.(*net.IPNet); ok && ipnet.IP != nil {
				if v4 := ipnet.IP.To4(); v4 != nil {
					if isPrivateLanIPv4(v4) {
						preferred = append(preferred, v4)
					} else if !(v4[0] == 198 && (v4[1] == 18 || v4[1] == 19)) && !(v4[0] == 169 && v4[1] == 254) {
						fallback = append(fallback, v4)
					}
				}
			}
		}
	}
	return append(preferred, fallback...)
}

func detectLanIPs() []net.IP {
	ips := []net.IP{net.ParseIP("127.0.0.1"), net.ParseIP("::1")}
	ips = append(ips, detectPhysicalLanIPs()...)
	if ifaces, err := net.Interfaces(); err == nil {
		for _, iface := range ifaces {
			if (iface.Flags&net.FlagUp) == 0 || (iface.Flags&net.FlagLoopback) != 0 {
				continue
			}
			if addrs, err := iface.Addrs(); err == nil {
				for _, a := range addrs {
					if ipnet, ok := a.(*net.IPNet); ok && ipnet.IP != nil {
						if v4 := ipnet.IP.To4(); v4 != nil {
							dup := false
							for _, ex := range ips {
								if ex.Equal(v4) {
									dup = true
									break
								}
							}
							if !dup {
								ips = append(ips, v4)
							}
						}
					}
				}
			}
		}
	}
	return ips
}

func loadOrCreateRootCA(certDir string) (*x509.Certificate, *ecdsa.PrivateKey, []byte, error) {
	caCertPath := filepath.Join(certDir, "rootCA.crt")
	caKeyPath := filepath.Join(certDir, "rootCA.key")

	if certPEM, err1 := os.ReadFile(caCertPath); err1 == nil {
		if keyPEM, err2 := os.ReadFile(caKeyPath); err2 == nil {
			cb, _ := pem.Decode(certPEM)
			kb, _ := pem.Decode(keyPEM)
			if cb != nil && kb != nil {
				if caCert, err3 := x509.ParseCertificate(cb.Bytes); err3 == nil && time.Now().Before(caCert.NotAfter.Add(-24*time.Hour)) {
					if caKey, err4 := x509.ParseECPrivateKey(kb.Bytes); err4 == nil {
						return caCert, caKey, certPEM, nil
					}
				}
			}
		}
	}

	caKey, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		return nil, nil, nil, err
	}
	serial, _ := rand.Int(rand.Reader, new(big.Int).Lsh(big.NewInt(1), 128))
	hostName, _ := os.Hostname()
	if hostName == "" {
		hostName = "C28"
	}
	caTmpl := &x509.Certificate{
		SerialNumber: serial,
		Subject: pkix.Name{
			CommonName:   "RemoteDeck Root CA (" + hostName + ")",
			Organization: []string{"RemoteDeck"},
		},
		NotBefore:             time.Now().Add(-time.Hour),
		NotAfter:              time.Now().Add(10 * 365 * 24 * time.Hour),
		KeyUsage:              x509.KeyUsageCertSign | x509.KeyUsageCRLSign,
		BasicConstraintsValid: true,
		IsCA:                  true,
		MaxPathLen:            0,
		MaxPathLenZero:        true,
	}
	caDER, err := x509.CreateCertificate(rand.Reader, caTmpl, caTmpl, &caKey.PublicKey, caKey)
	if err != nil {
		return nil, nil, nil, err
	}
	caCert, err := x509.ParseCertificate(caDER)
	if err != nil {
		return nil, nil, nil, err
	}
	keyDER, err := x509.MarshalECPrivateKey(caKey)
	if err != nil {
		return nil, nil, nil, err
	}
	certPEM := pem.EncodeToMemory(&pem.Block{Type: "CERTIFICATE", Bytes: caDER})
	keyPEM := pem.EncodeToMemory(&pem.Block{Type: "EC PRIVATE KEY", Bytes: keyDER})
	_ = os.WriteFile(caCertPath, certPEM, 0o644)
	_ = os.WriteFile(caKeyPath, keyPEM, 0o600)
	return caCert, caKey, certPEM, nil
}

// loadOrGenerateGatewayTLS creates a persistent local Root CA (installable once on mobile to eliminate
// browser warnings & unlock full-screen PWA) and signs a 397-day leaf certificate covering all LAN IPs.
func loadOrGenerateGatewayTLS(certDir string) (tls.Certificate, []byte, error) {
	_ = os.MkdirAll(certDir, 0o700)
	caCert, caKey, caPEM, err := loadOrCreateRootCA(certDir)
	if err != nil {
		return tls.Certificate{}, nil, err
	}

	leafKey, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		return tls.Certificate{}, nil, err
	}
	serial, _ := rand.Int(rand.Reader, new(big.Int).Lsh(big.NewInt(1), 128))
	hostName, _ := os.Hostname()
	dnsNames := []string{"localhost"}
	if hostName != "" {
		dnsNames = append(dnsNames, hostName)
	}

	// Keep leaf validity <= 397 days per Apple/Chromium/HarmonyOS TLS baseline requirements
	leafTmpl := &x509.Certificate{
		SerialNumber: serial,
		Subject: pkix.Name{
			CommonName:   "RemoteDeck LAN Gateway",
			Organization: []string{"RemoteDeck"},
		},
		NotBefore:             time.Now().Add(-time.Hour),
		NotAfter:              time.Now().Add(397 * 24 * time.Hour),
		KeyUsage:              x509.KeyUsageDigitalSignature | x509.KeyUsageKeyEncipherment,
		ExtKeyUsage:           []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth},
		BasicConstraintsValid: true,
		DNSNames:              dnsNames,
		IPAddresses:           detectLanIPs(),
	}

	leafDER, err := x509.CreateCertificate(rand.Reader, leafTmpl, caCert, &leafKey.PublicKey, caKey)
	if err != nil {
		return tls.Certificate{}, nil, err
	}
	leafKeyDER, err := x509.MarshalECPrivateKey(leafKey)
	if err != nil {
		return tls.Certificate{}, nil, err
	}

	fullChainPEM := append(
		pem.EncodeToMemory(&pem.Block{Type: "CERTIFICATE", Bytes: leafDER}),
		caPEM...,
	)
	leafKeyPEM := pem.EncodeToMemory(&pem.Block{Type: "EC PRIVATE KEY", Bytes: leafKeyDER})
	_ = os.WriteFile(filepath.Join(certDir, "gateway_cert.pem"), fullChainPEM, 0o600)
	_ = os.WriteFile(filepath.Join(certDir, "gateway_key.pem"), leafKeyPEM, 0o600)

	pair, err := tls.X509KeyPair(fullChainPEM, leafKeyPEM)
	return pair, caPEM, err
}
