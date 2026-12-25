package netio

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
	"time"
)

// LoadOrCreateSelfSignedCert generates or loads a self-signed ECDSA TLS certificate
// containing SANs for localhost, 127.0.0.1, and all current LAN IPv4 addresses.
func LoadOrCreateSelfSignedCert(cacheDir string, lanIPs []string) (tls.Certificate, error) {
	if cacheDir == "" {
		cfgDir, err := os.UserConfigDir()
		if err == nil {
			cacheDir = filepath.Join(cfgDir, "lowmic")
		} else {
			cacheDir = filepath.Join(os.TempDir(), "lowmic")
		}
	}
	_ = os.MkdirAll(cacheDir, 0o700)

	certPath := filepath.Join(cacheDir, "cert.pem")
	keyPath := filepath.Join(cacheDir, "key.pem")

	// Reuse existing cert if valid and covers current LAN IPs
	if cert, err := tls.LoadX509KeyPair(certPath, keyPath); err == nil && certCoversIPs(cert, lanIPs) {
		return cert, nil
	}

	priv, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		return tls.Certificate{}, err
	}

	serial, err := rand.Int(rand.Reader, new(big.Int).Lsh(big.NewInt(1), 128))
	if err != nil {
		return tls.Certificate{}, err
	}

	ipSANs := []net.IP{net.ParseIP("127.0.0.1"), net.ParseIP("::1")}
	for _, s := range lanIPs {
		if ip := net.ParseIP(s); ip != nil {
			ipSANs = append(ipSANs, ip)
		}
	}

	tmpl := &x509.Certificate{
		SerialNumber: serial,
		Subject: pkix.Name{
			CommonName:   "LowMic Local Server",
			Organization: []string{"LowMic"},
		},
		NotBefore:             time.Now().Add(-1 * time.Hour),
		NotAfter:              time.Now().Add(365 * 24 * time.Hour),
		KeyUsage:              x509.KeyUsageKeyEncipherment | x509.KeyUsageDigitalSignature,
		ExtKeyUsage:           []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth},
		BasicConstraintsValid: true,
		DNSNames:              []string{"localhost", "lowmic.local"},
		IPAddresses:           ipSANs,
	}

	derBytes, err := x509.CreateCertificate(rand.Reader, tmpl, tmpl, &priv.PublicKey, priv)
	if err != nil {
		return tls.Certificate{}, err
	}

	keyBytes, err := x509.MarshalECPrivateKey(priv)
	if err != nil {
		return tls.Certificate{}, err
	}

	certPEM := pem.EncodeToMemory(&pem.Block{Type: "CERTIFICATE", Bytes: derBytes})
	keyPEM := pem.EncodeToMemory(&pem.Block{Type: "EC PRIVATE KEY", Bytes: keyBytes})

	_ = os.WriteFile(certPath, certPEM, 0o600)
	_ = os.WriteFile(keyPath, keyPEM, 0o600)

	return tls.X509KeyPair(certPEM, keyPEM)
}

func certCoversIPs(cert tls.Certificate, lanIPs []string) bool {
	if len(cert.Certificate) == 0 {
		return false
	}
	parsed, err := x509.ParseCertificate(cert.Certificate[0])
	if err != nil || time.Now().After(parsed.NotAfter.Add(-24*time.Hour)) {
		return false
	}
	have := make(map[string]bool, len(parsed.IPAddresses))
	for _, ip := range parsed.IPAddresses {
		have[ip.String()] = true
	}
	for _, s := range lanIPs {
		if !have[s] {
			return false
		}
	}
	return true
}
