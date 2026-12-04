// MITM test proxy for SimpleGo relay authentication (Phone 02b).
// Lab use only. Every mode must be refused by the device.
//
//	own       self-made Ed25519 CA and leaf: CA hash differs from keyHash
//	replay    the real relay chain [leaf, CA], signed with another key:
//	          CertificateVerify fails
//	leafonly  only the real leaf, real leaf key: chain is not [leaf, CA]
//	fakeleaf  [fake leaf, real CA]: leaf not signed by the pinned CA
//	forward   real chain and real leaf key (as if the relay key were
//	          stolen), traffic relayed to the real relay over a second TLS
//	          connection: the SMP sessionId belongs to the other connection
//	stall     accept TCP, read the ClientHello, then send nothing
//	truncate  send a few bytes of garbage, then close
//	tcp       plain TCP pass-through to -upstream (no TLS here): control
//	          case against the real relay, or a relay whose CA does not
//	          match the keyHash the client holds
package main

import (
	"crypto/ed25519"
	"crypto/rand"
	"crypto/tls"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/pem"
	"flag"
	"io"
	"log"
	"math/big"
	"net"
	"os"
	"path/filepath"
	"time"
)

func readPEM(path string) []byte {
	b, err := os.ReadFile(path)
	if err != nil {
		log.Fatal(err)
	}
	blk, _ := pem.Decode(b)
	if blk == nil {
		log.Fatalf("no PEM in %s", path)
	}
	return blk.Bytes
}

func makeCert(cn string, isCA bool, pub ed25519.PublicKey, parent *x509.Certificate, parentKey ed25519.PrivateKey) ([]byte, *x509.Certificate) {
	tpl := &x509.Certificate{
		SerialNumber:          big.NewInt(time.Now().UnixNano()),
		Subject:               pkix.Name{CommonName: cn},
		NotBefore:             time.Now().Add(-time.Hour),
		NotAfter:              time.Now().Add(24 * time.Hour),
		BasicConstraintsValid: true,
		IsCA:                  isCA,
	}
	if isCA {
		tpl.KeyUsage = x509.KeyUsageCertSign | x509.KeyUsageDigitalSignature
	} else {
		tpl.KeyUsage = x509.KeyUsageDigitalSignature
		tpl.ExtKeyUsage = []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth}
	}
	if parent == nil {
		parent = tpl
	}
	der, err := x509.CreateCertificate(rand.Reader, tpl, parent, pub, parentKey)
	if err != nil {
		log.Fatal(err)
	}
	c, _ := x509.ParseCertificate(der)
	return der, c
}

func main() {
	mode := flag.String("mode", "own", "own|replay|leafonly|fakeleaf|forward|stall|truncate|tcp")
	listen := flag.String("listen", ":5240", "listen address")
	upstream := flag.String("upstream", "127.0.0.1:5233", "real relay (forward mode)")
	cfg := flag.String("cfg", "", "lab relay config dir (ca.crt, server.crt, server.key)")
	flag.Parse()
	if *cfg == "" {
		log.Fatal("-cfg is required")
	}

	realCA := readPEM(filepath.Join(*cfg, "ca.crt"))
	realLeaf := readPEM(filepath.Join(*cfg, "server.crt"))
	k, err := x509.ParsePKCS8PrivateKey(readPEM(filepath.Join(*cfg, "server.key")))
	if err != nil {
		log.Fatal(err)
	}
	realLeafKey := k.(ed25519.PrivateKey)

	_, otherKey, _ := ed25519.GenerateKey(rand.Reader)
	fakeCAPub, fakeCAKey, _ := ed25519.GenerateKey(rand.Reader)
	fakeCADER, fakeCA := makeCert("fake CA", true, fakeCAPub, nil, fakeCAKey)
	fakeLeafPub, fakeLeafKey, _ := ed25519.GenerateKey(rand.Reader)
	fakeLeafDER, _ := makeCert("relay", false, fakeLeafPub, fakeCA, fakeCAKey)

	var cert tls.Certificate
	switch *mode {
	case "own":
		cert = tls.Certificate{Certificate: [][]byte{fakeLeafDER, fakeCADER}, PrivateKey: fakeLeafKey}
	case "replay":
		cert = tls.Certificate{Certificate: [][]byte{realLeaf, realCA}, PrivateKey: otherKey}
	case "leafonly":
		cert = tls.Certificate{Certificate: [][]byte{realLeaf}, PrivateKey: realLeafKey}
	case "fakeleaf":
		cert = tls.Certificate{Certificate: [][]byte{fakeLeafDER, realCA}, PrivateKey: fakeLeafKey}
	case "forward":
		cert = tls.Certificate{Certificate: [][]byte{realLeaf, realCA}, PrivateKey: realLeafKey}
	case "stall", "truncate", "tcp":
	default:
		log.Fatalf("unknown mode %s", *mode)
	}
	conf := &tls.Config{
		Certificates: []tls.Certificate{cert},
		MinVersion:   tls.VersionTLS13,
		NextProtos:   []string{"smp/1"},
	}

	ln, err := net.Listen("tcp", *listen)
	if err != nil {
		log.Fatal(err)
	}
	log.Printf("mode=%s listening on %s", *mode, *listen)
	for {
		c, err := ln.Accept()
		if err != nil {
			log.Fatal(err)
		}
		go handle(c, *mode, conf, *upstream)
	}
}

func handle(c net.Conn, mode string, conf *tls.Config, upstream string) {
	defer c.Close()
	log.Printf("connection from %s", c.RemoteAddr())
	switch mode {
	case "stall":
		buf := make([]byte, 4096)
		c.SetReadDeadline(time.Now().Add(5 * time.Second))
		n, _ := c.Read(buf)
		log.Printf("stall: read %d bytes, now silent until the client gives up", n)
		c.SetReadDeadline(time.Time{})
		io.Copy(io.Discard, c)
		log.Printf("stall: client closed")
		return
	case "truncate":
		buf := make([]byte, 4096)
		c.Read(buf)
		c.Write([]byte{0x16, 0x03, 0x03, 0x00})
		log.Printf("truncate: sent 4 bytes, closing")
		return
	case "tcp":
		up, err := net.Dial("tcp", upstream)
		if err != nil {
			log.Printf("upstream: %v", err)
			return
		}
		defer up.Close()
		done := make(chan struct{}, 2)
		go func() { n, _ := io.Copy(up, c); log.Printf("tcp client->relay %d bytes", n); done <- struct{}{} }()
		go func() { n, _ := io.Copy(c, up); log.Printf("tcp relay->client %d bytes", n); done <- struct{}{} }()
		<-done
		return
	}
	tc := tls.Server(c, conf)
	if err := tc.Handshake(); err != nil {
		log.Printf("handshake ended: %v", err)
		return
	}
	log.Printf("TLS up with client (alpn=%s)", tc.ConnectionState().NegotiatedProtocol)
	if mode != "forward" {
		n, err := io.Copy(io.Discard, tc)
		log.Printf("client sent %d bytes after handshake, then: %v", n, err)
		return
	}
	up, err := tls.Dial("tcp", upstream, &tls.Config{
		InsecureSkipVerify: true,
		MinVersion:         tls.VersionTLS13,
		NextProtos:         []string{"smp/1"},
	})
	if err != nil {
		log.Printf("upstream: %v", err)
		return
	}
	defer up.Close()
	done := make(chan struct{}, 2)
	go func() { n, _ := io.Copy(up, tc); log.Printf("client->relay %d bytes", n); done <- struct{}{} }()
	go func() { n, _ := io.Copy(tc, up); log.Printf("relay->client %d bytes", n); done <- struct{}{} }()
	<-done
}
