/*
 * This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of
 * the MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * The client's side of REALITY, after Xray-core's transport/internet/reality/reality.go
 * (https://github.com/XTLS/Xray-core, MPL-2.0): a ClientHello like Chrome's whose session id only
 * the server can read, and the check that the certificate that comes back is the server's.
 */
package main

import (
	"bufio"
	"bytes"
	"context"
	"crypto/aes"
	"crypto/cipher"
	"crypto/ecdh"
	"crypto/ed25519"
	"crypto/hkdf"
	"crypto/hmac"
	"crypto/sha256"
	"crypto/sha512"
	"crypto/x509"
	"encoding/binary"
	"errors"
	"io"
	"math/rand/v2"
	"net"
	"net/http"
	"time"

	utls "github.com/refraction-networking/utls"
	"golang.org/x/net/http2"
)

type client struct {
	serverName string
	publicKey  *ecdh.PublicKey
	shortID    [8]byte
}

func (c *client) handshake(ctx context.Context, conn net.Conn) (tlsConn, error) {
	var authKey []byte
	verified := false
	config := &utls.Config{
		ServerName:             c.serverName,
		InsecureSkipVerify:     true, // the check is the one below
		SessionTicketsDisabled: true,
	}
	config.VerifyPeerCertificate = func(raw [][]byte, _ [][]*x509.Certificate) error {
		if len(raw) == 0 {
			return errors.New("no certificate")
		}
		certificate, err := x509.ParseCertificate(raw[0])
		if err != nil {
			return err
		}
		// Ours is signed with what only the holder of the private key can derive
		if public, ok := certificate.PublicKey.(ed25519.PublicKey); ok {
			mac := hmac.New(sha512.New, authKey)
			mac.Write(public)
			verified = hmac.Equal(mac.Sum(nil), certificate.Signature)
		}
		return nil
	}

	tls := utls.UClient(conn, config, utls.HelloChrome_Auto)
	if err := tls.BuildHandshakeState(); err != nil {
		return nil, err
	}
	hello := tls.HandshakeState.Hello
	const sessionIDAt = 39 // in the raw ClientHello
	if len(hello.Raw) < sessionIDAt+32 {
		return nil, errors.New("ClientHello too short")
	}
	id := make([]byte, 32)
	copy(hello.Raw[sessionIDAt:], id) // zero while it is authenticated
	copy(id, []byte{26, 11, 9, 0})    // the version of Xray this follows; a server may ask for one
	binary.BigEndian.PutUint32(id[4:], uint32(time.Now().Unix()))
	copy(id[8:], c.shortID[:])

	if tls.HandshakeState.State13.KeyShareKeys == nil {
		return nil, errors.New("the fingerprint has no TLS 1.3 key share")
	}
	private := tls.HandshakeState.State13.KeyShareKeys.Ecdhe
	if private == nil {
		private = tls.HandshakeState.State13.KeyShareKeys.MlkemEcdhe
	}
	if private == nil {
		return nil, errors.New("the fingerprint has no X25519 key share")
	}
	shared, err := private.ECDH(c.publicKey)
	if err != nil {
		return nil, err
	}
	if authKey, err = hkdf.Key(sha256.New, shared, hello.Random[:20], "REALITY", 32); err != nil {
		return nil, err
	}
	block, err := aes.NewCipher(authKey)
	if err != nil {
		return nil, err
	}
	aead, err := cipher.NewGCM(block)
	if err != nil {
		return nil, err
	}
	hello.SessionId = aead.Seal(nil, hello.Random[20:], id[:16], hello.Raw)
	copy(hello.Raw[sessionIDAt:], hello.SessionId)
	if !bytes.Equal(hello.Raw[sessionIDAt:sessionIDAt+32], hello.SessionId) {
		return nil, errors.New("session id not in place")
	}

	if err = tls.HandshakeContext(ctx); err != nil {
		return nil, err
	}
	if !verified {
		return nil, &realSiteError{tls, c.serverName}
	}
	return tls, nil
}

// The handshake worked, with the real site's certificate: the server has another key or doesn't
// know the short id, or someone between sent the connection there
type realSiteError struct {
	tls        *utls.UConn
	serverName string
}

func (e *realSiteError) Error() string {
	return "the real " + e.serverName + " answered: wrong key or short id, or not our server"
}

// A browser that got this far asks for a page: do that too, rather than hang up right after the
// handshake as only a REALITY client would. One page, not the links on it as Xray does
func (e *realSiteError) visit() {
	e.tls.SetDeadline(time.Now().Add(30 * time.Second))
	request, err := http.NewRequest("GET", "https://"+e.serverName+"/", nil)
	if err != nil {
		return
	}
	// The browser the ClientHello says it is
	request.Header.Set("User-Agent", "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "+
		"(KHTML, like Gecko) Chrome/"+utls.HelloChrome_Auto.Version+".0.0.0 Safari/537.36")
	request.Header.Set("Accept", "text/html,application/xhtml+xml,application/xml;q=0.9,"+
		"image/avif,image/webp,image/apng,*/*;q=0.8")
	request.Header.Set("Accept-Language", "en-US,en;q=0.9")
	request.Header.Set("Upgrade-Insecure-Requests", "1")
	request.Header.Set("Sec-Fetch-Site", "none")
	request.Header.Set("Sec-Fetch-Mode", "navigate")
	request.Header.Set("Sec-Fetch-User", "?1")
	request.Header.Set("Sec-Fetch-Dest", "document")

	var response *http.Response
	if e.tls.ConnectionState().NegotiatedProtocol == "h2" {
		client, err := (&http2.Transport{}).NewClientConn(e.tls)
		if err != nil {
			return
		}
		response, err = client.RoundTrip(request)
		if err != nil {
			return
		}
	} else {
		if err = request.Write(e.tls); err != nil {
			return
		}
		if response, err = http.ReadResponse(bufio.NewReader(e.tls), request); err != nil {
			return
		}
	}
	defer response.Body.Close()
	io.Copy(io.Discard, io.LimitReader(response.Body, 4<<20))
	// Someone looks at it
	time.Sleep(2*time.Second + rand.N(6*time.Second))
}
